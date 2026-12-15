#include "assh.h"

#include <stdio.h>
#include <string.h>

#define DEFAULT_BIND "0.0.0.0"

static void serve(Connection *client, const char *password, int encrypt, const char *start)
{
    Session session;
    char command[COMMAND_MAX + 2];
    static char output[OUTPUT_MAX + 1];

    if (!net_timeout(client, 10000) || !server_handshake(client, password, encrypt) ||
        !net_timeout(client, 0)) {
        fputs("asshd: Connection setup or authentication failed.\n", stderr);
        return;
    }
    session.encrypted = client->encrypted;
    strcpy(session.cwd, start);
    while (read_line(client, command, sizeof(command))) {
        int ok;
        if (!valid_line(command)) {
            strcpy(output, "Expected one UTF-8 command.");
            ok = 0;
        } else {
            printf("asshd> %s\n", command);
            fflush(stdout);
            if (!strncmp(command, "pull ", 5) || !strncmp(command, "push ", 5))
                ok = server_transfer(client, session.cwd, command, output);
            else
                ok = execute(&session, command, output);
        }
        if (ok < 0) {
            fputs("asshd: File transfer interrupted or invalid transfer data.\n", stderr);
            break;
        }
        if (!ok) fprintf(stderr, "asshd: %s\n", output);
        if (!send_reply(client, ok, output)) {
            fputs("asshd: Failed to send reply.\n", stderr);
            break;
        }
    }
}

static void usage(void)
{
    puts("Usage: asshd [--encrypt] [-p PORT] [--bind IPv4] [--root DIRECTORY]\n"
         "Defaults: " DEFAULT_BIND ":" ASSH_PORT " (all IPv4 interfaces), start in the current directory.\n"
         "Use --bind 127.0.0.1 for local connections only.\n"
         "Clients can read and create files. Use --root to limit access to one tree.\n"
         "Password required: enter it at startup or set ASSH_PASSWORD.\n"
         "Use --encrypt on both peers for encrypted AgentSSH. Default: cleartext.");
}

int main(int argc, char **argv)
{
    const char *address = DEFAULT_BIND, *port = ASSH_PORT, *root = NULL;
    const char *password;
    char start[PATH_CAP];
    Connection listener, client;
    int i, encrypt = 0;
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help")) {
            usage();
            return 0;
        } else if (!strcmp(argv[i], "--encrypt")) {
            encrypt = 1;
        } else if (!strcmp(argv[i], "--bind") && i + 1 < argc) {
            address = argv[++i];
        } else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
            port = argv[++i];
        } else if (!strcmp(argv[i], "--root") && i + 1 < argc) {
            root = argv[++i];
        } else {
            usage();
            return 2;
        }
    }
    if (!valid_port(port)) {
        fputs("Invalid port.\n", stderr);
        return 2;
    }
    if (!fs_init(root, start)) {
        fprintf(stderr, "Cannot use '%s' as the server directory.\n", root ? root : ".");
        return 2;
    }
    password = read_password("Set AgentSSH server password: ");
    if (!password) return 2;
    init_diagnostics();
    if (!net_init()) return 1;
    if (!net_listen(&listener, address, port)) {
        fprintf(stderr, "Cannot listen on %s:%s.\n", address, port);
        net_cleanup();
        return 1;
    }
    printf("asshd listening on %s:%s (%s, password required, read/create %s: %s)\n",
           address, port, encrypt ? ENC_NAME : "cleartext",
           root ? "root" : "local drives, starting directory", root ? root : start);
    fflush(stdout);
    while (net_accept(&listener, &client)) {
        serve(&client, password, encrypt, start);
        net_close(&client);
    }
    fputs("Accept failed.\n", stderr);
    net_close(&listener);
    net_cleanup();
    return 1;
}
