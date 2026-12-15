#include "assh.h"

#include <stdio.h>
#include <string.h>

void display_reply(int ok, const char *output)
{
    FILE *stream = ok ? stdout : stderr;
    /* Let the C text stream translate each logical newline exactly once.
     * The HTTP response retains the original line endings. */
    do {
        size_t n = strcspn(output, "\r\n");
        fwrite(output, 1, n, stream);
        fputc('\n', stream);
        output += n;
        if (*output == '\r') ++output;
        if (*output == '\n') ++output;
    } while (*output);
    fflush(stream);
}

static int run(Connection *server, const char *command)
{
    static char output[OUTPUT_MAX + 1];
    int ok = request(server, command, output);
    if (ok < 0) {
        fputs("Lost connection or invalid AgentSSH reply.\n", stderr);
        return 1;
    }
    display_reply(ok, output);
    return ok ? 0 : 2;
}

static int interactive(Connection *server)
{
    char line[COMMAND_MAX + 4];
    int first = 1;
    if (run(server, "shell")) return 1;
    for (;;) {
        const char *command = line;
        size_t n = 0;
        int ch, invalid = 0;
        fputs("assh> ", stdout);
        fflush(stdout);
        while ((ch = getchar()) != EOF && ch != '\n') {
            if (!ch || n == sizeof(line) - 1) invalid = 1;
            else line[n++] = (char)ch;
        }
        if (ch == EOF && !n) return 0;
        line[n] = '\0';
        /* Windows PowerShell may prefix redirected UTF-8 input with a BOM. */
        if (first && !strncmp(line, "\xef\xbb\xbf", 3)) command += 3;
        first = 0;
        if (invalid || (*command && !valid_line(command))) {
            fputs("Expected one UTF-8 command, at most 4096 bytes.\n", stderr);
            continue;
        }
        if (!*command) continue;
        if (!strcmp(command, "exit") || !strcmp(command, "quit")) return 0;
        if (run(server, command) == 1) return 1;
    }
}

static int join_args(int argc, char **argv, char *command)
{
    size_t used = 0;
    int verb = !strcmp(argv[0], "exec") ? 1 : 0;
    int transfer = verb < argc &&
                   (!strcmp(argv[verb], "pull") || !strcmp(argv[verb], "push"));
    int i;
    for (i = 0; i < argc; ++i) {
        size_t length = strlen(argv[i]);
        /* Preserve path boundaries after the calling shell removes quotes. */
        int quote = transfer && i > verb && (!length || strchr(argv[i], ' '));
        if (used + length + (i != 0) + 2 * quote > COMMAND_MAX) return 0;
        if (i) command[used++] = ' ';
        if (quote) command[used++] = '"';
        memcpy(command + used, argv[i], length);
        used += length;
        if (quote) command[used++] = '"';
    }
    command[used] = '\0';
    return valid_line(command);
}

static void usage(void)
{
    puts("Usage: assh HOST [--encrypt] [-p PORT] [COMMAND [ARG ...]]\n"
         "       assh HOST [--encrypt] [-p PORT] --http HTTP_PORT\n"
         "HOST comes first. Options follow it, then the command.\n"
         "Files: pull REMOTE [LOCAL] or push LOCAL [REMOTE] (new files only).\n"
         "Default port " ASSH_PORT ". Omit COMMAND to enter the portable shell.\n"
         "Password required: enter it when prompted or set ASSH_PASSWORD.\n"
         "Use --encrypt on both peers for encrypted AgentSSH. Default: cleartext.");
}

int main(int argc, char **argv)
{
    const char *host, *port = ASSH_PORT, *http_port = NULL;
    const char *password;
    char command[COMMAND_MAX + 1] = "";
    Connection server;
    int i = 2, result = 1, encrypt = 0;
    if (argc > 1 && !strcmp(argv[1], "--help")) {
        usage();
        return 0;
    }
    if (argc < 2 || argv[1][0] == '-') {
        usage();
        return 2;
    }
    host = argv[1];
    /* Options follow HOST. The first other word starts the remote command, so
     * its own options pass through. A misspelled option is never sent as one. */
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "--help")) {
            usage();
            return 0;
        } else if (!strcmp(argv[i], "--encrypt")) {
            encrypt = 1;
        } else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
            port = argv[++i];
        } else if (!strcmp(argv[i], "--http") && i + 1 < argc) {
            http_port = argv[++i];
        } else {
            usage();
            return 2;
        }
        ++i;
    }
    if (!valid_port(port) || (http_port && (!valid_port(http_port) || i != argc))) {
        usage();
        return 2;
    }
    if (i < argc && !join_args(argc - i, argv + i, command)) {
        fputs("Expected one UTF-8 command, at most 4096 bytes.\n", stderr);
        return 2;
    }
    /* Prompt before connecting so typing time does not count against the handshake. */
    password = read_password("AgentSSH password: ");
    if (!password) return 1;
    if (!net_init()) return 1;
    if (!net_connect(&server, host, port)) {
        fprintf(stderr, "Cannot connect to %s:%s.\n", host, port);
        net_cleanup();
        return 1;
    }
    /* Only the handshake is timed. A remote command may run for a long time. */
    if (!net_timeout(&server, 10000) || !client_handshake(&server, password, encrypt) ||
        !net_timeout(&server, 0)) {
        fputs("AgentSSH handshake failed. Check the password and --encrypt on both peers.\n",
              stderr);
    } else if (http_port) {
        result = http_serve(&server, http_port);
    } else if (!*command || !strcmp(command, "shell")) {
        result = interactive(&server);
    } else {
        result = run(&server, command);
    }
    net_close(&server);
    net_cleanup();
    return result;
}
