#include "assh.h"

#include <stdio.h>
#include <string.h>

/* One full chunk, including its big-endian length, fits one ENC1 record.
 * Zero ends the file; 0xffff aborts without committing a partial file. */
#define CHUNK_BYTES 4094
#define CHUNK_ABORT 65535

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
    }
}

/* The client sends only the remote path. A normal error reply before READY
 * means neither peer should enter binary mode. */
int server_transfer(Connection *client, const char *cwd, const char *command)
{
    char path[PATH_CAP], message[80];
    int push = !strncmp(command, "push ", 5);
    TransferFile *file;
    uint64_t total = 0;
    int ok;
    if (!command[5] || !fs_resolve(cwd, command + 5, path))
        return send_reply(client, 0, "Invalid remote path.");
    file = fs_open_transfer(path, push);
    if (!file)
        return send_reply(client, 0, push ? "Cannot create remote file. Use a new filename."
                                          : "Cannot open remote file for reading.");
    if (!send_reply(client, 1, "READY")) {
        fs_finish(file, 0);
        return 0;
    }
    ok = push ? receive_file(client, file, &total) : send_file(client, file, &total);
    if (!fs_finish(file, ok == 1) && ok == 1) ok = 0;
    if (ok < 0) return 0;
    if (!ok) return send_reply(client, 0, "File transfer failed.");
    summary(message, push, total);
    return send_reply(client, 1, message);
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

static int paths(const char *args, char *source, char *destination)
{
    const char *rest = path_arg(args, source);
    const char *name = source, *p;
    if (!rest) return 0;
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
    return !strchr("/\\", destination[strlen(destination) - 1]);
}

static int client_transfer(Connection *server, int push, const char *args, char *output)
{
    char source[PATH_CAP], destination[PATH_CAP], cwd[PATH_CAP], path[PATH_CAP];
    char wire[PATH_CAP + 5], expected[80];
    TransferFile *file;
    uint64_t total = 0;
    int ok, result;
    if (!paths(args, source, destination)) {
        strcpy(output, push ? "Usage: push LOCAL [REMOTE]" : "Usage: pull REMOTE [LOCAL]");
        return 0;
    }
    if (!fs_init(NULL, cwd) || !fs_resolve(cwd, push ? source : destination, path)) {
        strcpy(output, "Invalid local path.");
        return 0;
    }
    file = fs_open_transfer(path, !push);
    if (!file) {
        strcpy(output, push ? "Cannot open local file for reading."
                            : "Cannot create local file. Use a new filename.");
        return 0;
    }
    snprintf(wire, sizeof(wire), "%s %s", push ? "push" : "pull", push ? destination : source);
    result = send_line(server, wire) ? read_reply(server, output) : -1;
    if (result != 1 || strcmp(output, "READY")) {
        fs_finish(file, 0);
        return result == 1 ? -1 : result;
    }
    ok = push ? send_file(server, file, &total) : receive_file(server, file, &total);
    result = ok < 0 ? -1 : read_reply(server, output);
    summary(expected, push, total);
    if (result == 1 && strcmp(output, expected)) result = -1;
    if (!fs_finish(file, ok == 1 && result == 1) && result == 1) ok = 0;
    if (!ok && result == 1) {
        strcpy(output, push ? "Cannot read local file." : "Cannot complete local download.");
        return 0;
    }
    return result;
}

/* CLI, interactive shell and HTTP all enter here. Only status text ever
 * reaches output; file data goes directly between the transport and disk. */
int request(Connection *c, const char *command, char *output)
{
    const char *verb = command + strspn(command, " ");
    if (!valid_line(command)) return -1;
    if (!strncmp(verb, "exec ", 5)) {
        verb += 5;
        verb += strspn(verb, " ");
    }
    if ((!strncmp(verb, "pull", 4) || !strncmp(verb, "push", 4)) &&
        (!verb[4] || verb[4] == ' ')) {
        const char *args = verb + 4;
        return client_transfer(c, !strncmp(verb, "push", 4), args + strspn(args, " "), output);
    }
    return send_line(c, command) ? read_reply(c, output) : -1;
}
