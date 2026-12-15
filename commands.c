#include "assh.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static const char help[] =
    "help             Show this list\n"
    "status           Show protocol and capabilities\n"
    "os               Describe the server's operating system\n"
    "shell            Show the portable shell greeting\n"
    "exec COMMAND     Run COMMAND (the prefix is optional)\n"
    "echo [TEXT]      Return text\n"
    "date             Show UTC time\n"
    "pwd              Show the session directory\n"
    "cd [PATH]        Change the session directory (.. for parent, / for root)\n"
    "ls [PATH]        List a directory\n"
    "cat PATH         Read a UTF-8 text file\n"
    "pull [-f] [-r] REMOTE [LOCAL]  Download a file, or a directory with -r\n"
    "push [-f] [-r] LOCAL [REMOTE]  Upload a file, or a directory with -r\n"
    "Transfers make new files unless -f allows replacing. Quote paths with spaces.\n"
    "With exec=on in status, anything else runs in the server's own shell,\n"
    "starting in the session directory, e.g. gcc --version or git status.";

/* Characters that give echo text a meaning in /bin/sh or cmd.exe. */
#define SHELL_SYNTAX "$`\"'\\|&;<>()*?[]{}~#!%^"

static void send_text(ExecStream *out, size_t n)
{
    if (!n || out->failed) return;
    make_text(out->text, &n);
    if (!send_output(out->client, out->text, n)) out->failed = 1;
}

void exec_stream(ExecStream *out, const char *data, size_t length)
{
    char held[3];
    size_t n = out->held + length, keep = 0, i;
    memcpy(out->text + out->held, data, length);
    /* Find a character at the end whose last bytes have not arrived yet. */
    for (i = 1; i <= 3 && i <= n; ++i) {
        unsigned int ch = (unsigned char)out->text[n - i];
        if (ch < 0x80) break;
        if (ch >= 0xc0) {
            if (i < (ch >= 0xf0 ? 4u : ch >= 0xe0 ? 3u : 2u)) keep = i;
            break;
        }
    }
    memcpy(held, out->text + n - keep, keep);
    send_text(out, n - keep);
    memcpy(out->text, held, keep);
    out->held = keep;
}

int exec_finish(ExecStream *out, unsigned long status, char *output)
{
    send_text(out, out->held);
    output[0] = '\0';
    if (out->failed) return -1;
    if (!status) return 1;
    snprintf(output, 48, "[exit %lu]", status);
    return 0;
}

static int error_reply(char *output, const char *message)
{
    strcpy(output, message);
    return 0;
}

static const char *split_verb(const char *line, char *verb, size_t capacity)
{
    size_t n = strcspn(line, " ");
    if (!n || n >= capacity) return NULL;
    memcpy(verb, line, n);
    verb[n] = '\0';
    line += n;
    return line + strspn(line, " ");
}

/* The portable file commands take the rest of the line as one literal path. */
static int file_command(Session *session, const char *verb, const char *arg, char *output)
{
    char path[PATH_CAP];
    if (!*arg && !strcmp(verb, "cat")) return error_reply(output, "Usage: cat PATH");
    if (!*arg && !strcmp(verb, "cd")) arg = "/";
    if (!fs_resolve(session->cwd, arg, path)) return error_reply(output, "Invalid path.");
    if (!strcmp(verb, "ls")) return fs_list(path, output);
    if (!strcmp(verb, "cat")) return fs_cat(path, output);
    if (!fs_directory(path)) return error_reply(output, "Directory unavailable.");
    strcpy(session->cwd, path);
    strcpy(output, path);
    return 1;
}

/* A shell user may quote the directory or go through a link. Shell commands
 * such as "cd build && make" are not one directory and return 0 here. */
static int host_cd(Session *session, const char *arg, char *output)
{
    char plain[COMMAND_MAX + 1], path[PATH_CAP];
    size_t n = strlen(arg);
    if (n >= 2 && (arg[0] == '"' || arg[0] == '\'') && arg[n - 1] == arg[0]) {
        memcpy(plain, arg + 1, n - 2);
        plain[n - 2] = '\0';
        arg = plain;
    }
    if ((!fs_resolve(session->cwd, arg, path) || !fs_directory(path)) &&
        !host_chdir(session->cwd, arg, path)) return 0;
    strcpy(session->cwd, path);
    strcpy(output, path);
    return 1;
}

int execute(Connection *client, Session *session, const char *command, char *output)
{
    char verb[32];
    const char *line = command + strspn(command, " ");
    const char *arg = split_verb(line, verb, sizeof(verb));
    int shell = session->exec_enabled;
    /* "exec" is an optional prefix. Dispatch on the command that follows. */
    if (arg && !strcmp(verb, "exec")) {
        line = arg;
        arg = split_verb(line, verb, sizeof(verb));
    }
    if (!*line) return error_reply(output, "Usage: exec COMMAND");

    if (!arg) {
        /* Too long for a portable verb, such as a full path to a program. */
    } else if (!strcmp(verb, "echo") && !(shell && strpbrk(arg, SHELL_SYNTAX))) {
        strcpy(output, arg);
        return 1;
    } else if (!strcmp(verb, "help") && !*arg) {
        strcpy(output, help);
        return 1;
    } else if (!strcmp(verb, "status") && !*arg) {
        strcpy(output, ASSH_VERSION " shell=portable encryption=");
        strcat(output, session->encrypted ? ENC_NAME : "none");
        strcat(output, " files=read-write transfers=pull,push,replace,tree"
                       " output=stream exec=");
        strcat(output, shell ? "on" : "off");
        return 1;
    } else if (!strcmp(verb, "os") && !*arg) {
        if (!host_os(output)) return error_reply(output, "System description unavailable.");
        return 1;
    } else if (!strcmp(verb, "shell") && !*arg) {
        strcpy(output, "AgentSSH portable shell. Type help for commands, exit to leave.");
        return 1;
    } else if (!strcmp(verb, "date") && !*arg) {
        time_t now = time(NULL);
        struct tm *utc = gmtime(&now);
        if (!utc || !strftime(output, OUTPUT_MAX + 1, "%Y-%m-%dT%H:%M:%SZ", utc))
            return error_reply(output, "Clock unavailable.");
        return 1;
    } else if (!strcmp(verb, "pwd") && !*arg) {
        strcpy(output, session->cwd);
        return 1;
    } else if (!strcmp(verb, "cd") || !strcmp(verb, "ls") || !strcmp(verb, "cat")) {
        int ok = file_command(session, verb, arg, output);
        if (ok || !shell || !*arg) return ok;
        if (!strcmp(verb, "cd") && host_cd(session, arg, output)) return 1;
        /* Shell usage such as "ls -la" is not one path and continues below. */
    }
    if (!shell)
        return error_reply(output, "Unsupported command. This server runs with "
                                   "--root or --no-exec. Try help.");
    return host_exec(client, session->cwd, line, output);
}
