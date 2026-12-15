#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "assh.h"

#define NATIVE_CAP (2 * PATH_CAP + 8)
/* Empty for ordinary drive navigation; otherwise the native --root path. */
static WCHAR root[PATH_CAP + 4];

static int local_drive(WCHAR letter)
{
    WCHAR drive[] = L"C:\\";
    UINT type;
    if (!((letter >= L'A' && letter <= L'Z') || (letter >= L'a' && letter <= L'z')))
        return 0;
    drive[0] = letter;
    type = GetDriveTypeW(drive);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE ||
           type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

static int directory(const WCHAR *name)
{
    DWORD attr = GetFileAttributesW(name);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

int fs_init(const char *path, char *start)
{
    WCHAR input[PATH_CAP];
    DWORD n;
    if (path && !*path) return 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path ? path : ".", -1,
                             input, PATH_CAP)) return 0;
    /* Only local drive paths. Extended syntax avoids DOS device aliases. */
    wcscpy(root, L"\\\\?\\");
    n = GetFullPathNameW(input, PATH_CAP, root + 4, NULL);
    if (n < 3 || n >= PATH_CAP || root[5] != L':' || root[6] != L'\\' ||
        !local_drive(root[4])) return 0;
    while (n > 3 && root[n + 3] == L'\\') {
        --n;
        root[4 + n] = L'\0';
    }
    if (!directory(root)) return 0;
    if (path) {
        strcpy(start, "\\");
    } else {
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, root + 4, -1,
                                 start, PATH_CAP, NULL, NULL)) return 0;
        root[0] = L'\0';
    }
    return 1;
}

static int separator(char ch)
{
    return ch == '/' || ch == '\\';
}

/* Keep a canonical UTF-8 session path in Windows' own notation: C:\foo
 * normally, \foo with --root. A typed path may use / as well, as it may
 * elsewhere on Windows. Never use the process-wide current directory for
 * relative paths. */
int fs_resolve(const char *cwd, const char *arg, char *path)
{
    size_t base = *root ? 1 : 3;
    size_t used;
    if (separator(arg[0]) && separator(arg[1])) return 0; /* UNC/device paths */
    if (arg[0] && arg[1] == ':') {
        char drive = arg[0];
        if (drive >= 'a' && drive <= 'z') drive = (char)(drive - 'a' + 'A');
        if (*root || drive < 'A' || drive > 'Z' || (arg[2] && !separator(arg[2]))) return 0;
        strcpy(path, "C:\\");
        path[0] = drive;
        arg += 2;
    } else if (separator(*arg)) {
        memcpy(path, cwd, base);
        path[base] = '\0';
    } else {
        strcpy(path, cwd);
    }
    if (strpbrk(arg, ":*?\"<>|")) return 0;
    used = strlen(path);
    while (*arg) {
        size_t n;
        while (separator(*arg)) ++arg;
        n = strcspn(arg, "/\\");
        if (!n) break;
        if (n == 2 && !memcmp(arg, "..", 2)) {
            if (used == base && *root) return 0;
            while (used > base && path[used - 1] != '\\') --used;
            if (used > base) --used;
        } else if (n != 1 || *arg != '.') {
            if (used + (used > base) + n >= PATH_CAP) return 0;
            if (used > base) path[used++] = '\\';
            memcpy(path + used, arg, n);
            used += n;
        }
        arg += n;
    }
    path[used] = '\0';
    return 1;
}

/* A name from another system's listing may hold characters that are path
 * syntax here. Such an entry is refused, not read as a path. */
int fs_child(const char *directory, const char *name, char *path)
{
    if (!*name || !strcmp(name, ".") || !strcmp(name, "..") || strpbrk(name, "/\\:")) return 0;
    return fs_resolve(directory, name, path);
}

enum Lookup { EXISTING_FILE, EXISTING_DIR, NEW_FILE, ANY_FILE };

/* Walk every component, rejecting junctions and other reparse points.
 * The exported tree must be trusted not to change during lookup. */
static int lookup(const char *path, WCHAR *name, enum Lookup kind)
{
    WCHAR relative[PATH_CAP], *part;
    size_t used;
    if (*root) {
        wcscpy(name, root);
    } else {
        if (!local_drive((WCHAR)path[0]) || path[1] != ':') return 0;
        wcscpy(name, L"\\\\?\\C:\\");
        name[4] = (WCHAR)path[0];
        path += 2;
    }
    used = wcslen(name);
    if (*path != '\\' || strpbrk(path, "/:*?\"<>|") || !directory(name)) return 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path + 1, -1,
                             relative, PATH_CAP)) return 0;
    part = relative;
    if (!*part) return kind == EXISTING_DIR;
    while (*part) {
        WCHAR *end = wcschr(part, L'\\');
        size_t n;
        DWORD attr;
        if (end) *end = L'\0';
        n = wcslen(part);
        if (!n || part[n - 1] == L'.' || part[n - 1] == L' ') return 0;
        if (name[used - 1] != L'\\') name[used++] = L'\\';
        wcscpy(name + used, part);
        used += n;
        attr = GetFileAttributesW(name);
        if (!end && (kind == NEW_FILE || kind == ANY_FILE) &&
            attr == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
        if (!end && kind == NEW_FILE) return 0;
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return 0;
        if (!end && kind == ANY_FILE) return !(attr & FILE_ATTRIBUTE_DIRECTORY);
        if (!end) return !!(attr & FILE_ATTRIBUTE_DIRECTORY) == (kind == EXISTING_DIR);
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
        part = end + 1;
    }
    return 0;
}

int fs_directory(const char *path)
{
    WCHAR name[NATIVE_CAP];
    return lookup(path, name, EXISTING_DIR);
}

int fs_list(const char *path, char *output)
{
    WCHAR name[NATIVE_CAP];
    WIN32_FIND_DATAW item;
    HANDLE search;
    size_t used = 0;
    strcpy(output, "Directory unavailable.");
    if (!lookup(path, name, EXISTING_DIR)) return 0;
    if (name[wcslen(name) - 1] != L'\\') wcscat(name, L"\\");
    wcscat(name, L"*");
    search = FindFirstFileW(name, &item);
    if (search == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return 0;
        output[0] = '\0';
        return 1;
    }
    do {
        char entry[4 * MAX_PATH];
        int bytes;
        if (!wcscmp(item.cFileName, L".") || !wcscmp(item.cFileName, L"..") ||
            (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, item.cFileName,
                                    -1, entry, sizeof(entry), NULL, NULL);
        if (!bytes || !valid_line(entry)) continue;
        if (used + (size_t)bytes + 1 > OUTPUT_MAX) {
            FindClose(search);
            strcpy(output, "Directory listing exceeds 64 KiB.");
            return 0;
        }
        memcpy(output + used, entry, (size_t)bytes - 1);
        used += (size_t)bytes - 1;
        /* The listing format is the same on every host: a directory ends in /. */
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) output[used++] = '/';
        output[used++] = '\n';
    } while (FindNextFileW(search, &item));
    if (GetLastError() != ERROR_NO_MORE_FILES) {
        FindClose(search);
        strcpy(output, "Directory read failed.");
        return 0;
    }
    FindClose(search);
    output[used] = '\0';
    return 1;
}

/* Windows refuses an open that clashes with another program's handle. Share
 * everything, so reading a file never stops its owner from writing, renaming
 * or deleting it, and a file that is open for writing can be read. A log
 * stays usable while it is pulled, as it does on other systems. */
static HANDLE open_read(const WCHAR *name)
{
    return CreateFileW(name, GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
}

int fs_cat(const char *path, char *output)
{
    WCHAR name[NATIVE_CAP];
    HANDLE file;
    DWORD count = 0;
    BOOL ok;
    strcpy(output, "File unavailable.");
    if (!lookup(path, name, EXISTING_FILE)) return 0;
    file = open_read(name);
    if (file == INVALID_HANDLE_VALUE) return 0;
    ok = GetFileType(file) == FILE_TYPE_DISK &&
         ReadFile(file, output, OUTPUT_MAX + 1, &count, NULL);
    CloseHandle(file);
    if (!ok || count > OUTPUT_MAX || !valid_text(output, count, 1)) {
        strcpy(output, "Expected a readable UTF-8 text file of at most 64 KiB.");
        return 0;
    }
    output[count] = '\0';
    return 1;
}

int fs_mkdir(const char *path)
{
    WCHAR name[NATIVE_CAP];
    if (lookup(path, name, NEW_FILE)) return CreateDirectoryW(name, NULL) != 0;
    return lookup(path, name, EXISTING_DIR);
}

struct TransferFile {
    HANDLE handle;
    int replace;
    WCHAR target[NATIVE_CAP];
    WCHAR staging[NATIVE_CAP + 32];
};

/* Stage next to the destination so publication is a same-volume rename.
 * CREATE_NEW and, unless replacing, a non-replacing rename protect both
 * names from races. */
static HANDLE create_staging(TransferFile *file)
{
    static const WCHAR hex[] = L"0123456789abcdef";
    uint8_t id[8];
    WCHAR *p;
    size_t i;
    if (!random_bytes(id, sizeof(id))) return INVALID_HANDLE_VALUE;
    wcscpy(file->staging, file->target);
    p = wcsrchr(file->staging, L'\\') + 1;
    wcscpy(p, L".assh-");
    p += 6;
    for (i = 0; i < sizeof(id); ++i) {
        *p++ = hex[id[i] >> 4];
        *p++ = hex[id[i] & 15];
    }
    wcscpy(p, L".part");
    return CreateFileW(file->staging, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL, NULL);
}

TransferFile *fs_open_transfer(const char *path, int mode)
{
    TransferFile *file = calloc(1, sizeof(*file));
    int writing = mode != TRANSFER_READ;
    if (!file) return NULL;
    file->replace = mode == TRANSFER_REPLACE;
    if (!lookup(path, file->target, !writing ? EXISTING_FILE :
                                    file->replace ? ANY_FILE : NEW_FILE)) {
        free(file);
        return NULL;
    }
    if (writing) {
        file->handle = create_staging(file);
    } else {
        file->handle = open_read(file->target);
    }
    if (file->handle == INVALID_HANDLE_VALUE) {
        free(file);
        return NULL;
    }
    if (GetFileType(file->handle) != FILE_TYPE_DISK) {
        fs_finish(file, 0);
        return NULL;
    }
    return file;
}

int fs_read_chunk(TransferFile *file, char *data, int capacity)
{
    DWORD n;
    if (!ReadFile(file->handle, data, (DWORD)capacity, &n, NULL)) return -1;
    return (int)n;
}

int fs_write_chunk(TransferFile *file, const char *data, int length)
{
    DWORD n;
    return WriteFile(file->handle, data, (DWORD)length, &n, NULL) && n == (DWORD)length;
}

int fs_finish(TransferFile *file, int commit)
{
    int writing = file->staging[0] != 0;
    int ok = 1;
    if (writing && commit && !FlushFileBuffers(file->handle)) ok = 0;
    if (!CloseHandle(file->handle)) ok = 0;
    if (writing) {
        if (commit && ok && !MoveFileExW(file->staging, file->target,
                                         file->replace ? MOVEFILE_REPLACE_EXISTING : 0))
            ok = 0;
        if (!commit || !ok) DeleteFileW(file->staging);
    }
    free(file);
    return ok;
}
