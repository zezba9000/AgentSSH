#include "assh.h"

#include <string.h>
#include <time.h>

static const char help[] =
    "help             Show this list\n"
    "status           Show protocol and capabilities\n"
    "shell            Show the portable shell greeting\n"
    "exec COMMAND     Run one portable command\n"
    "echo [TEXT]      Return text\n"
    "date             Show UTC time\n"
    "pwd              Show the session directory\n"
    "cd [PATH]        Change directory (default /)\n"
    "ls [PATH]        List a directory\n"
    "cat PATH         Read a UTF-8 text file";

static int error_reply(char *output, const char *message)
{
    strcpy(output, message);
    return 0;
}

/* Paths on the wire always use '/', irrespective of the host filesystem.
 * Produce one canonical absolute path, never a parent of the export. */
static int resolve(const char *cwd, const char *arg, char *path)
{
    size_t used;
    strcpy(path, *arg == '/' ? "/" : cwd);
    used = strlen(path);
    while (*arg) {
        const char *part;
        size_t n;
        while (*arg == '/') ++arg;
        part = arg;
        while (*arg && *arg != '/') ++arg;
        n = (size_t)(arg - part);
        if (!n || (n == 1 && *part == '.')) continue;
        if (n == 2 && !memcmp(part, "..", 2)) {
            if (used == 1) return 0;
            while (used > 1 && path[used - 1] != '/') --used;
            if (used > 1) --used;
        } else {
            if (used > 1 && used < PATH_CAP - 1) path[used++] = '/';
            if (n >= PATH_CAP - used) return 0;
            memcpy(path + used, part, n);
            used += n;
        }
        path[used] = '\0';
    }
    return 1;
}

static const char *split_verb(const char *line, char *verb, size_t capacity)
{
    size_t n;
    while (*line == ' ') ++line;
    n = strcspn(line, " ");
    if (!n || n >= capacity) return NULL;
    memcpy(verb, line, n);
    verb[n] = '\0';
    line += n;
    while (*line == ' ') ++line;
    return line;
}

int execute(Session *session, const char *command, char *output)
{
    char verb[32], path[PATH_CAP];
    const char *arg = split_verb(command, verb, sizeof(verb));
    if (arg && !strcmp(verb, "exec")) arg = split_verb(arg, verb, sizeof(verb));
    if (!arg) return error_reply(output, "Expected a command. Try help.");

    if (!strcmp(verb, "echo")) {
        strcpy(output, arg);
    } else if (!strcmp(verb, "help") && !*arg) {
        strcpy(output, help);
    } else if (!strcmp(verb, "status") && !*arg) {
        strcpy(output, ASSH_VERSION " shell=portable encryption=none files=read-only");
    } else if (!strcmp(verb, "shell") && !*arg) {
        strcpy(output, "AgentSSH portable shell. Type help for commands, exit to leave.");
    } else if (!strcmp(verb, "date") && !*arg) {
        time_t now = time(NULL);
        struct tm *utc = gmtime(&now);
        if (!utc || !strftime(output, OUTPUT_MAX + 1, "%Y-%m-%dT%H:%M:%SZ", utc))
            return error_reply(output, "Clock unavailable.");
    } else if (!strcmp(verb, "pwd") && !*arg) {
        strcpy(output, session->cwd);
    } else if (!strcmp(verb, "cd") || !strcmp(verb, "ls") || !strcmp(verb, "cat")) {
        if (!*arg && !strcmp(verb, "cat")) return error_reply(output, "Usage: cat PATH");
        if (!*arg && !strcmp(verb, "cd")) arg = "/";
        if (!resolve(session->cwd, arg, path)) return error_reply(output, "Invalid path.");
        if (!strcmp(verb, "ls")) return fs_list(path, output);
        if (!strcmp(verb, "cat")) return fs_cat(path, output);
        if (!fs_directory(path)) return error_reply(output, "Directory unavailable.");
        strcpy(session->cwd, path);
        strcpy(output, path);
    } else {
        return error_reply(output, "Unknown command or invalid arguments. Try help.");
    }
    return 1;
}
