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

void display_output(void *context, const char *text, size_t length)
{
    Display *display = context;
    size_t i;
    /* As above: CR, LF and CRLF each become one newline. */
    for (i = 0; i < length; ++i) {
        char ch = text[i];
        int after_carriage = display->carriage;
        display->carriage = ch == '\r';
        if (ch == '\n' && after_carriage) continue;
        if (ch == '\r') ch = '\n';
        fputc(ch, stdout);
        display->newline = ch == '\n';
    }
    display->written = 1;
    fflush(stdout);
}

void display_end(Display *display, int ok, const char *output)
{
    if (display->written && !display->newline) {
        fputc('\n', stdout);
        fflush(stdout);
    }
    /* A command with no output at all still prints its empty reply. */
    if (!display->written || *output) display_reply(ok, output);
}

int open_session(Connection *server, const Login *login, int retry)
{
    if (!net_connect(server, login->host, login->port, retry)) {
        fprintf(stderr, "Cannot connect to %s:%s.\n", login->host, login->port);
        return 0;
    }
    /* Only the handshake is timed. A remote command may run for a long time. */
    if (net_timeout(server, 10000) && client_handshake(server, login->password, login->encrypt) &&
        net_timeout(server, 0)) return 1;
    fputs("AgentSSH handshake failed. Check the password and --encrypt on both peers.\n",
          stderr);
    net_close(server);
    return 0;
}

/* AgentManager also watches these two diagnostic lines on stderr. */
uint64_t retry_later(void)
{
    fputs("AgentSSH: reconnecting in 5 seconds.\n", stderr);
    return net_millis() + 5000;
}

int retry_wait(uint64_t deadline)
{
    uint64_t now = net_millis();
    return now >= deadline ? 0 : (int)(deadline - now);
}

void reconnected(void)
{
    fputs("AgentSSH: reconnected.\n", stderr);
}

static int run(Connection *server, const char *command)
{
    static char output[OUTPUT_MAX + 1];
    Display display = {0, 0, 0};
    int ok = request(server, command, output, display_output, &display);
    if (ok < 0) {
        display_end(&display, 0, "Lost connection or invalid AgentSSH reply.");
        return 1;
    }
    display_end(&display, ok, output);
    return ok ? 0 : 2;
}

static int interactive(const Login *login)
{
    Connection server;
    uint64_t retry_at = 0;
    char line[COMMAND_MAX + 4];
    int first = 1;
    /* Do not hide another piped line from the platform input wait. */
    setvbuf(stdin, NULL, _IONBF, 0);
    if (!open_session(&server, login, 0)) return 1;
    if (run(&server, "shell")) {
        net_close(&server);
        return 1;
    }
    for (;;) {
        const char *command = line;
        size_t n = 0;
        int ch, invalid = 0;
        if (retry_at) {
            /* Keep exit, quit and EOF working while disconnected. */
            if (net_wait_input(NULL, retry_wait(retry_at)) <= 0) {
                if (open_session(&server, login, 1)) {
                    retry_at = 0;
                    reconnected();
                    puts("New session in the server's starting directory.");
                } else retry_at = retry_later();
                continue;
            }
        } else {
            fputs("assh> ", stdout);
            fflush(stdout);
            if (net_wait_input(&server, -1) < 0) {
                putchar('\n');
                net_close(&server);
                retry_at = retry_later();
                continue;
            }
        }
        while ((ch = getchar()) != EOF && ch != '\n') {
            if (!ch || n == sizeof(line) - 1) invalid = 1;
            else line[n++] = (char)ch;
        }
        if (ch == EOF && !n) break;
        line[n] = '\0';
        /* Windows PowerShell may prefix redirected UTF-8 input with a BOM. */
        if (first && !strncmp(line, "\xef\xbb\xbf", 3)) command += 3;
        first = 0;
        if (invalid || (*command && !valid_line(command))) {
            fputs("Expected one UTF-8 command, at most 4096 bytes.\n", stderr);
            continue;
        }
        if (!*command) continue;
        if (!strcmp(command, "exit") || !strcmp(command, "quit")) break;
        if (retry_at) {
            fputs("Disconnected. Command not sent.\n", stderr);
        } else if (run(&server, command) == 1) {
            /* The server may already have run this command. Discard the line. */
            net_close(&server);
            retry_at = retry_later();
        }
    }
    if (!retry_at) net_close(&server);
    return 0;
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
         "Files: pull [-f] [-r] REMOTE [LOCAL] or push [-f] [-r] LOCAL [REMOTE].\n"
         "       -f replaces existing files, -r copies a directory.\n"
         "Default port " ASSH_PORT ". Omit COMMAND to enter the portable shell.\n"
         "Shell and HTTP reconnect after 5 seconds on disconnect. Commands are never replayed.\n"
         "Password required: enter it when prompted or set ASSH_PASSWORD.\n"
         "Use --encrypt on both peers for encrypted AgentSSH. Default: cleartext.");
}

int main(int argc, char **argv)
{
    const char *host, *port = ASSH_PORT, *http_port = NULL;
    const char *password;
    char command[COMMAND_MAX + 1] = "";
    Login login;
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
    login.host = host;
    login.port = port;
    login.password = password;
    login.encrypt = encrypt;
    if (http_port) {
        /* The bridge opens its own sessions, one for each running request. */
        result = http_serve(&login, http_port);
    } else if (!*command || !strcmp(command, "shell")) {
        result = interactive(&login);
    } else {
        Connection server;
        if (open_session(&server, &login, 0)) {
            result = run(&server, command);
            net_close(&server);
        }
    }
    net_cleanup();
    return result;
}
