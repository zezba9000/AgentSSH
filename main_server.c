#include "assh.h"

#include <stdio.h>
#include <string.h>

static void serve(Connection *client, const char *password)
{
    Session session;
    char command[COMMAND_MAX + 2];
    static char output[OUTPUT_MAX + 1];

    if (!net_timeout(client, 10000) || !server_handshake(client, password) ||
        !net_timeout(client, 0)) return;
    strcpy(session.cwd, "/");
    while (read_line(client, command, sizeof(command))) {
        int ok;
        if (!valid_line(command)) {
            if (!send_reply(client, 0, "Expected one UTF-8 command.")) break;
            continue;
        }
        ok = execute(&session, command, output);
        if (!send_reply(client, ok, output)) break;
    }
}

static void usage(void)
{
    puts("Usage: asshd [-p PORT] [--bind IPv4] [--root DIRECTORY]\n"
         "Defaults: 127.0.0.1:" ASSH_PORT ", root is the current directory.\n"
         "Password required: enter it at startup or set ASSH_PASSWORD.\n"
         "All traffic is cleartext.");
}

int main(int argc, char **argv)
{
    const char *address = "127.0.0.1", *port = ASSH_PORT, *root = ".";
    const char *password;
    Connection listener, client;
    int i;
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help")) {
            usage();
            return 0;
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
    if (!fs_init(root)) {
        fprintf(stderr, "Cannot use '%s' as the server directory.\n", root);
        return 2;
    }
    password = read_password("Set AgentSSH server password: ");
    if (!password) return 2;
    if (!net_init()) return 1;
    if (!net_listen(&listener, address, port)) {
        fprintf(stderr, "Cannot listen on %s:%s.\n", address, port);
        net_cleanup();
        return 1;
    }
    printf("asshd listening on %s:%s (cleartext, password required, read-only root: %s)\n",
           address, port, root);
    fflush(stdout);
    while (net_accept(&listener, &client)) {
        serve(&client, password);
        net_close(&client);
    }
    fputs("Accept failed.\n", stderr);
    net_close(&listener);
    net_cleanup();
    return 1;
}
