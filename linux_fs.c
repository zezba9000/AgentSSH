#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/stdio.h>
#endif

#include "assh.h"

/* O_PATH pins a directory without opening it for read. macOS has no O_PATH,
 * so the directory must be readable. O_NOFOLLOW still rejects a symlink. */
#ifdef __APPLE__
#define DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW)
#else
#define DIR_FLAGS (O_PATH | O_DIRECTORY | O_NOFOLLOW)
#endif

/* Pin the server's explicit root for its lifetime. The client and unrestricted
 * server use absolute paths starting at the host's /. */
static int root_fd = -1;

int fs_init(const char *root, char *start)
{
    if (root_fd >= 0) {
        close(root_fd);
        root_fd = -1;
    }
    if (!root) return getcwd(start, PATH_CAP) && valid_line(start);
    root_fd = open(root, DIR_FLAGS | O_CLOEXEC);
    if (root_fd < 0) return 0;
    strcpy(start, "/");
    return 1;
}

int fs_resolve(const char *cwd, const char *arg, char *path)
{
    size_t used;
    strcpy(path, *arg == '/' ? "/" : cwd);
    used = strlen(path);
    while (*arg) {
        size_t n;
        while (*arg == '/') ++arg;
        n = strcspn(arg, "/");
        if (!n) break;
        if (n == 2 && !memcmp(arg, "..", 2)) {
            if (used == 1 && root_fd >= 0) return 0;
            while (used > 1 && path[used - 1] != '/') --used;
            if (used > 1) --used;
        } else if (n != 1 || *arg != '.') {
            if (used + (used > 1) + n >= PATH_CAP) return 0;
            if (used > 1) path[used++] = '/';
            memcpy(path + used, arg, n);
            used += n;
        }
        arg += n;
    }
    path[used] = '\0';
    return 1;
}

int fs_child(const char *directory, const char *name, char *path)
{
    if (!*name || !strcmp(name, ".") || !strcmp(name, "..") || strchr(name, '/')) return 0;
    return fs_resolve(directory, name, path);
}

/* Open one component at a time so O_NOFOLLOW applies to every directory.
 * If leaf is requested, stop at the parent and return the final name. */
static int walk(const char *path, const char **leaf)
{
    char part[PATH_CAP];
    int fd;
    if (*path != '/' || (leaf && path[strlen(path) - 1] == '/')) return -1;
    ++path;
    fd = root_fd < 0 ? open("/", DIR_FLAGS) : dup(root_fd);
    while (fd >= 0 && *path) {
        size_t n = strcspn(path, "/");
        int next;
        if (!n || n >= sizeof(part) || (n == 2 && !memcmp(path, "..", 2))) {
            close(fd);
            return -1;
        }
        if (leaf && !path[n]) {
            *leaf = path;
            return fd;
        }
        memcpy(part, path, n);
        part[n] = '\0';
        next = openat(fd, part, DIR_FLAGS);
        close(fd);
        fd = next;
        path += n;
        if (*path) ++path;
    }
    return fd;
}

int fs_directory(const char *path)
{
    int fd = walk(path, NULL);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

int fs_list(const char *path, char *output)
{
    int parent = walk(path, NULL), fd;
    DIR *dir;
    size_t used = 0;
    strcpy(output, "Directory unavailable.");
    if (parent < 0) return 0;
    fd = openat(parent, ".", O_RDONLY | O_DIRECTORY);
    close(parent);
    if (fd < 0) return 0;
    dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return 0;
    }
    for (;;) {
        struct dirent *entry;
        struct stat st;
        const char *name;
        int is_dir;
        size_t n;
        errno = 0;
        entry = readdir(dir);
        if (!entry) {
            int ok = !errno;
            closedir(dir);
            if (ok) output[used] = '\0';
            else strcpy(output, "Directory read failed.");
            return ok;
        }
        name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || !valid_line(name) ||
            fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW)) continue;
        is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !S_ISREG(st.st_mode)) continue;
        n = strlen(name);
        if (used + n + is_dir + 1 > OUTPUT_MAX) {
            closedir(dir);
            strcpy(output, "Directory listing exceeds 64 KiB.");
            return 0;
        }
        memcpy(output + used, name, n);
        used += n;
        if (is_dir) output[used++] = '/';
        output[used++] = '\n';
    }
}

static FILE *open_regular(const char *path)
{
    const char *name;
    struct stat st;
    FILE *stream = NULL;
    int parent = walk(path, &name), fd = -1;
    if (parent < 0) return NULL;
    if (!fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode))
        fd = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    close(parent);
    if (fd < 0) return NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode)) stream = fdopen(fd, "rb");
    if (!stream) close(fd);
    return stream;
}

int fs_cat(const char *path, char *output)
{
    FILE *stream = open_regular(path);
    size_t n;
    int ok;
    if (!stream) {
        strcpy(output, "File unavailable.");
        return 0;
    }
    n = fread(output, 1, OUTPUT_MAX + 1, stream);
    ok = !ferror(stream) && n <= OUTPUT_MAX && valid_text(output, n, 1);
    fclose(stream);
    if (!ok) {
        strcpy(output, "Expected a readable UTF-8 text file of at most 64 KiB.");
        return 0;
    }
    output[n] = '\0';
    return 1;
}

int fs_mkdir(const char *path)
{
    const char *name;
    struct stat st;
    int parent = walk(path, &name), ok;
    if (parent < 0) return fs_directory(path); /* the root itself */
    ok = !mkdirat(parent, name, 0777) ||
         (errno == EEXIST && !fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) &&
          S_ISDIR(st.st_mode));
    close(parent);
    return ok;
}

struct TransferFile {
    FILE *stream;
    int parent;
    int replace;
    char target[PATH_CAP];
    char staging[32];
};

static FILE *create_staging(TransferFile *file, const char *path)
{
    const char *name;
    struct stat st;
    unsigned long long id;
    FILE *stream;
    int fd, existing;
    file->parent = walk(path, &name);
    if (file->parent < 0) return NULL;
    /* Only a regular file may be replaced, never a directory or a link. */
    existing = !fstatat(file->parent, name, &st, AT_SYMLINK_NOFOLLOW);
    if (existing) {
        if (!file->replace || !S_ISREG(st.st_mode)) return NULL;
    } else if (errno != ENOENT) return NULL;
    if (!random_bytes((uint8_t *)&id, sizeof(id))) return NULL;
    strcpy(file->target, name);
    snprintf(file->staging, sizeof(file->staging), ".assh-%016llx.part", id);
    fd = openat(file->parent, file->staging, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return NULL;
    /* A replaced file keeps its permissions, so a script stays executable. */
    if (existing && fchmod(fd, st.st_mode & 07777)) {
        close(fd);
        unlinkat(file->parent, file->staging, 0);
        return NULL;
    }
    stream = fdopen(fd, "wb");
    if (!stream) {
        close(fd);
        unlinkat(file->parent, file->staging, 0);
    }
    return stream;
}

TransferFile *fs_open_transfer(const char *path, int mode)
{
    TransferFile *file = malloc(sizeof(*file));
    if (!file) return NULL;
    file->parent = -1;
    file->replace = mode == TRANSFER_REPLACE;
    file->stream = mode == TRANSFER_READ ? open_regular(path) : create_staging(file, path);
    if (!file->stream) {
        if (file->parent >= 0) close(file->parent);
        free(file);
        return NULL;
    }
    return file;
}

int fs_read_chunk(TransferFile *file, char *data, int capacity)
{
    size_t n = fread(data, 1, (size_t)capacity, file->stream);
    return ferror(file->stream) ? -1 : (int)n;
}

int fs_write_chunk(TransferFile *file, const char *data, int length)
{
    return fwrite(data, 1, (size_t)length, file->stream) == (size_t)length;
}

int fs_finish(TransferFile *file, int commit)
{
    int dir = file->parent, ok = 1;
    if (dir >= 0 && commit && (fflush(file->stream) || fsync(fileno(file->stream)))) ok = 0;
    if (fclose(file->stream)) ok = 0;
    if (dir >= 0) {
        /* Unless replacing, refuse even a destination created after the
         * initial existence check. */
        if (commit && ok) {
            int replaced;
#ifdef __APPLE__
            /* RENAME_EXCL refuses an existing destination, as RENAME_NOREPLACE does. */
            replaced = file->replace ? renameat(dir, file->staging, dir, file->target)
                                     : renameatx_np(dir, file->staging, dir, file->target,
                                                    RENAME_EXCL);
#else
            replaced = file->replace ? renameat(dir, file->staging, dir, file->target)
                                     : renameat2(dir, file->staging, dir, file->target,
                                                 RENAME_NOREPLACE);
#endif
            if (replaced) ok = 0;
        }
        if (!commit || !ok) unlinkat(dir, file->staging, 0);
        close(dir);
    }
    free(file);
    return ok;
}
