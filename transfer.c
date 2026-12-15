#include "assh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One full chunk, including its big-endian length, fits one ENC1 record.
 * Zero ends the file; 0xffff aborts without committing a partial file. */
#define CHUNK_BYTES 4094
#define CHUNK_ABORT 65535
/* A verb, its options and a path. */
#define WIRE_CAP (PATH_CAP + 16)

void (*transfer_idle)(void);

static void summary(char *text, int push, uint64_t total)
{
    snprintf(text, 80, "%s %llu bytes.", push ? "Pushed" : "Pulled",
             (unsigned long long)total);
}

static int send_file(Connection *c, TransferFile *file, uint64_t *total)
{
    unsigned char frame[CHUNK_BYTES + 2];
    for (;;) {
        int n = fs_read_chunk(file, (char *)frame + 2, CHUNK_BYTES);
        unsigned int length = n < 0 ? CHUNK_ABORT : (unsigned int)n;
        frame[0] = (unsigned char)(length >> 8);
        frame[1] = (unsigned char)length;
        if (!transport_write(c, (const char *)frame, n > 0 ? (size_t)n + 2 : 2)) return -1;
        if (n <= 0) return n == 0;
        *total += (unsigned int)n;
        if (transfer_idle) transfer_idle();
    }
}

static int receive_file(Connection *c, TransferFile *file, uint64_t *total)
{
    unsigned char header[2];
    char data[CHUNK_BYTES];
    int ok = 1;
    for (;;) {
        unsigned int n;
        if (!read_bytes(c, (char *)header, 2)) return -1;
        n = ((unsigned int)header[0] << 8) | header[1];
        if (!n) return ok;
        if (n == CHUNK_ABORT) return 0;
        if (n > CHUNK_BYTES || !read_bytes(c, data, n)) return -1;
        /* Drain to the terminator after a disk error, so another command
         * can still run on this shell or HTTP session. */
        if (ok && !fs_write_chunk(file, data, (int)n)) ok = 0;
        *total += n;
        if (transfer_idle) transfer_idle();
    }
}

/* The client sends the verb, an optional word of options and the remote
 * path. A normal reply other than READY means neither peer enters binary
 * mode. Options: f replaces an existing file (push), d makes a directory
 * instead (push) and l lists one instead (pull). */
int server_transfer(Connection *client, const char *cwd, const char *command, char *output)
{
    char path[PATH_CAP];
    int push = !strncmp(command, "push ", 5);
    const char *arg = command + 5;
    TransferFile *file;
    uint64_t total = 0;
    int ok, replace = 0, directory = 0;
    if (*arg == '-') {
        for (++arg; *arg && *arg != ' '; ++arg) {
            if (push && *arg == 'f') replace = 1;
            else if (*arg == (push ? 'd' : 'l')) directory = 1;
            else {
                strcpy(output, "Unsupported transfer option.");
                return 0;
            }
        }
        if (*arg) ++arg;
    }
    if (!*arg || !fs_resolve(cwd, arg, path)) {
        strcpy(output, "Invalid remote path.");
        return 0;
    }
    if (directory && !push) return fs_list(path, output);
    if (directory) {
        strcpy(output, fs_mkdir(path) ? "" : "Cannot create remote directory.");
        return !*output;
    }
    file = fs_open_transfer(path, !push ? TRANSFER_READ :
                                  replace ? TRANSFER_REPLACE : TRANSFER_CREATE);
    if (!file) {
        strcpy(output, !push ? "Cannot open remote file for reading." :
                       replace ? "Cannot replace remote file." :
                       "Cannot create remote file. Use a new filename or -f.");
        return 0;
    }
    if (!send_reply(client, 1, "READY")) {
        fs_finish(file, 0);
        return -1;
    }
    ok = push ? receive_file(client, file, &total) : send_file(client, file, &total);
    if (!fs_finish(file, ok == 1) && ok == 1) ok = 0;
    if (ok < 0) return -1;
    if (!ok) strcpy(output, "File transfer failed.");
    else summary(output, push, total);
    return ok;
}

/* Quotes group spaces, not escape sequences. Windows backslashes are literal. */
static const char *path_arg(const char *s, char *path)
{
    int quoted = *s == '"';
    size_t n;
    if (quoted) ++s;
    n = strcspn(s, quoted ? "\"" : " \"");
    if (!n || n >= PATH_CAP || (quoted && s[n] != '"')) return NULL;
    memcpy(path, s, n);
    path[n] = '\0';
    s += n + quoted;
    if (*s && *s != ' ') return NULL;
    return s + strspn(s, " ");
}

static int paths(const char *args, char *source, char *destination, int directory)
{
    const char *rest = path_arg(args, source);
    const char *name = source, *p;
    size_t n;
    if (!rest) return 0;
    /* "push -r build/" names the directory, not something inside it. */
    for (n = strlen(source); directory && n > 1 && strchr("/\\", source[n - 1]);)
        source[--n] = '\0';
    for (p = source; *p; ++p) {
        if (*p == '/' || *p == '\\') name = p + 1;
    }
    if (!*name) return 0;
    if (!*rest) {
        strcpy(destination, name);
    } else {
        rest = path_arg(rest, destination);
        if (!rest || *rest) return 0;
    }
    return directory || !strchr("/\\", destination[strlen(destination) - 1]);
}

/* A remote path that starts with a dash would read as options. */
static void wire_line(char *wire, const char *verb, const char *path)
{
    snprintf(wire, WIRE_CAP, "%s %s%s", verb, *path == '-' ? "./" : "", path);
}

/* local is a resolved path on this computer; remote goes to the server as typed. */
static int transfer_file(Connection *server, int push, int replace, const char *local,
                         const char *remote, uint64_t *total, char *output)
{
    char wire[WIRE_CAP], expected[80];
    TransferFile *file;
    uint64_t bytes = 0;
    int ok, result;
    file = fs_open_transfer(local, push ? TRANSFER_READ :
                                   replace ? TRANSFER_REPLACE : TRANSFER_CREATE);
    if (!file) {
        strcpy(output, push ? "Cannot open local file for reading." :
                       replace ? "Cannot replace local file." :
                       "Cannot create local file. Use a new filename or -f.");
        return 0;
    }
    wire_line(wire, !push ? "pull" : replace ? "push -f" : "push", remote);
    result = send_line(server, wire) ? read_reply(server, output) : -1;
    if (result != 1 || strcmp(output, "READY")) {
        fs_finish(file, 0);
        return result == 1 ? -1 : result;
    }
    ok = push ? send_file(server, file, &bytes) : receive_file(server, file, &bytes);
    result = ok < 0 ? -1 : read_reply(server, output);
    summary(expected, push, bytes);
    if (result == 1 && strcmp(output, expected)) result = -1;
    if (!fs_finish(file, ok == 1 && result == 1) && result == 1) ok = 0;
    if (!ok && result == 1) {
        strcpy(output, push ? "Cannot read local file." : "Cannot complete local download.");
        return 0;
    }
    if (result == 1) *total += bytes;
    return result;
}

/* A remote path goes to the server as text. Both separators end a typed
 * directory, and / joins a name to it on every current server. */
static int join(char *path, const char *directory, const char *name)
{
    size_t n = strlen(directory);
    int separator = n && !strchr("/\\", directory[n - 1]);
    if (n + separator + strlen(name) >= PATH_CAP) return 0;
    sprintf(path, "%s%s%s", directory, separator ? "/" : "", name);
    return 1;
}

typedef struct {
    uint64_t bytes;
    unsigned long files;
} Totals;

/* Copy one directory: list the source, make the destination, then copy each
 * entry. The listing leaves out links and anything that is not a regular
 * file or a directory. Stops at the first failure. */
static int transfer_tree(Connection *server, int push, int replace, const char *local,
                         const char *remote, Totals *totals, char *output)
{
    char wire[WIRE_CAP];
    char *listing, *from, *to, *entry, *next;
    size_t size;
    int result;
    if (push) {
        result = fs_list(local, output);
        if (!result) strcpy(output, "Cannot read local directory.");
    } else {
        wire_line(wire, "pull -l", remote);
        result = send_line(server, wire) ? read_reply(server, output) : -1;
    }
    if (result != 1) return result;
    /* The listing and both child paths stay off the stack: trees can be deep. */
    size = strlen(output) + 1;
    listing = malloc(size + 2 * PATH_CAP);
    if (!listing) {
        strcpy(output, "Out of memory.");
        return 0;
    }
    memcpy(listing, output, size);
    from = listing + size;
    to = from + PATH_CAP;
    if (push) {
        wire_line(wire, "push -d", remote);
        result = send_line(server, wire) ? read_reply(server, output) : -1;
    } else if (!fs_mkdir(local)) {
        strcpy(output, "Cannot create local directory.");
        result = 0;
    }
    for (entry = listing; result == 1 && *entry; entry = next) {
        size_t n = strcspn(entry, "\n");
        int directory = n && entry[n - 1] == '/';
        next = entry + n + (entry[n] == '\n');
        entry[n - directory] = '\0';
        if (!*entry) continue;
        if (!fs_child(local, entry, from)) {
            snprintf(output, PATH_CAP + 40, "Cannot use this name locally. (%s)", entry);
            result = 0;
        } else if (!join(to, remote, entry)) {
            strcpy(output, "Path too long.");
            result = 0;
        } else if (directory) {
            result = transfer_tree(server, push, replace, from, to, totals, output);
        } else {
            result = transfer_file(server, push, replace, from, to, &totals->bytes, output);
            if (result == 1) ++totals->files;
            /* Say which file stopped the copy. */
            else if (!result) snprintf(output + strlen(output), PATH_CAP + 4, " (%s)", to);
        }
    }
    free(listing);
    return result;
}

static int client_transfer(Connection *server, int push, const char *args, char *output)
{
    char source[PATH_CAP], destination[PATH_CAP], cwd[PATH_CAP], path[PATH_CAP];
    const char *remote = push ? destination : source;
    Totals totals = {0, 0};
    int replace = 0, directory = 0, result;
    /* Options come first: -f replaces existing files, -r copies a directory. */
    while (*args == '-') {
        const char *p = args + 1;
        if (!*p || *p == ' ') break;
        for (; *p && *p != ' '; ++p) {
            if (*p == 'f') replace = 1;
            else if (*p == 'r') directory = 1;
            else break;
        }
        if (*p && *p != ' ') break;
        args = p + strspn(p, " ");
    }
    if (*args == '-' || !paths(args, source, destination, directory)) {
        strcpy(output, push ? "Usage: push [-f] [-r] LOCAL [REMOTE]"
                            : "Usage: pull [-f] [-r] REMOTE [LOCAL]");
        return 0;
    }
    if (!fs_init(NULL, cwd) || !fs_resolve(cwd, push ? source : destination, path)) {
        strcpy(output, "Invalid local path.");
        return 0;
    }
    if (directory || (push && replace)) {
        /* An older server would take the option as part of the filename. */
        result = send_line(server, "status") ? read_reply(server, output) : -1;
        if (result < 0) return -1;
        if (!result || !strstr(output, ",replace,tree")) {
            strcpy(output, "The server is too old for -f and -r. Update asshd.");
            return 0;
        }
    }
    if (!directory)
        return transfer_file(server, push, replace, path, remote, &totals.bytes, output);
    result = transfer_tree(server, push, replace, path, remote, &totals, output);
    if (result == 1)
        snprintf(output, 96, "%s %lu files, %llu bytes.", push ? "Pushed" : "Pulled",
                 totals.files, (unsigned long long)totals.bytes);
    return result;
}

int transfer_command(const char *command, const char **args)
{
    const char *verb = command + strspn(command, " ");
    int push;
    if (!strncmp(verb, "exec ", 5)) {
        verb += 5;
        verb += strspn(verb, " ");
    }
    push = !strncmp(verb, "push", 4);
    if ((!push && strncmp(verb, "pull", 4)) || (verb[4] && verb[4] != ' ')) return 0;
    *args = verb + 4 + strspn(verb + 4, " ");
    return push + 1;
}

/* CLI, interactive shell and HTTP all enter here. Only status text ever
 * reaches output; file data goes directly between the transport and disk. */
int request(Connection *c, const char *command, char *output, OutputSink sink,
            void *context)
{
    /* Not used during a transfer, the one place transfer_idle can run. */
    static char frame[OUTPUT_MAX + 1];
    OutputText collected;
    const char *args;
    size_t length;
    int kind;
    if (!valid_line(command)) return -1;
    kind = transfer_command(command, &args);
    if (kind) return client_transfer(c, kind == 2, args, output);
    if (!send_line(c, command)) return -1;
    collected.text = output;
    collected.length = 0;
    collected.truncated = 0;
    for (;;) {
        kind = read_frame(c, frame, &length);
        if (kind != 2) break;
        if (sink) sink(context, frame, length);
        else collect_output(&collected, frame, length);
    }
    if (kind >= 0) finish_output(&collected, frame);
    return kind;
}
