#include "lan.h"

#include <stdio.h>
#include <string.h>

#define DEFAULT_BIND "0.0.0.0"

static void serve(Connection *client, const char *password, int encrypt,
                  const char *start, int exec_enabled)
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
    session.exec_enabled = exec_enabled;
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
                ok = execute(client, &session, command, output);
        }
        if (ok < 0) {
            fputs("asshd: Client disconnected during a command or sent invalid transfer data.\n",
                  stderr);
            break;
        }
        if (!ok) {
            /* A failed host command ends with its exit status. Keep its output private. */
            const char *last = strrchr(output, '\n');
            fprintf(stderr, "asshd: %s\n", last ? last + 1 : output);
        }
        if (!send_reply(client, ok, output)) {
            fputs("asshd: Failed to send reply.\n", stderr);
            break;
        }
    }
}

static void usage(void)
{
    puts("Usage: asshd [--encrypt] [-p PORT] [--bind IPv4] [--root DIRECTORY] [--no-exec]\n"
         "             [--no-discovery] [--nat]\n"
         "Respond to LAN discovery on UDP 2222 unless --no-discovery is set.\n"
         "--nat requires the router to map the same external TCP port.\n"
         "Defaults: " DEFAULT_BIND ":" ASSH_PORT " (all IPv4 interfaces), start in the current directory.\n"
         "Runs client commands on this host's shell with the server account's rights.\n"
         "Use --no-exec (or --root) for the built-in file commands only.\n"
         "Use --bind 127.0.0.1 for local connections only.\n"
         "Password required: enter it at startup or set ASSH_PASSWORD.\n"
         "Use --encrypt on both peers for encrypted AgentSSH. Default: cleartext.");
}

int main(int argc, char **argv)
{
    const char *address = DEFAULT_BIND, *port = ASSH_PORT, *root = NULL;
    const char *password, *session = NULL;
    static char supplied[COMMAND_MAX + 1];
    char start[PATH_CAP];
    Connection listener, client, discovery;
    Connection *watch[] = {&listener, &discovery};
    int ready[2], discover = 1, nat = 0;
    unsigned int number;
    int i, encrypt = 0, no_exec = 0, exec_enabled;
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help")) {
            usage();
            return 0;
        } else if (!strcmp(argv[i], "--session") && i + 1 < argc) {
            /* Not for users: the Windows listener starts each session this way. */
            session = argv[++i];
        } else if (!strcmp(argv[i], "--nat")) {
            nat = 1;
        } else if (!strcmp(argv[i], "--no-discovery")) {
            discover = 0;
        } else if (!strcmp(argv[i], "--encrypt")) {
            encrypt = 1;
        } else if (!strcmp(argv[i], "--no-exec")) {
            no_exec = 1;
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
    /* A root-limited server is a file browser, so it never runs shell commands. */
    exec_enabled = !no_exec && !root;
    if (!valid_port(port)) {
        fputs("Invalid port.\n", stderr);
        return 2;
    }
    if (!fs_init(root, start)) {
        fprintf(stderr, "Cannot use '%s' as the server directory.\n", root ? root : ".");
        return 2;
    }
    if (session) {
        if (!net_init()) return 1;
        if (!host_adopt(session, &client, supplied)) {
            fputs("asshd: Cannot start the session.\n", stderr);
            net_cleanup();
            return 1;
        }
        serve(&client, supplied, encrypt, start, exec_enabled);
        net_close(&client);
        net_cleanup();
        return 0;
    }
    password = read_password("Set AgentSSH server password: ");
    if (!password) return 2;
    if (!net_init()) return 1;
    if (!net_listen(&listener, address, port)) {
        fprintf(stderr, "Cannot listen on %s:%s.\n", address, port);
        net_cleanup();
        return 1;
    }
    if (nat) {
        if (!encrypt) fputs("Warning: --nat exposes cleartext password and commands to the network.\n", stderr);
        if (!lan_watch_stop()) {
            fputs("Cannot map the NAT port without a shutdown handler.\n", stderr);
            net_close(&listener);
            net_cleanup();
            return 1;
        }
        if (!parse_number(port, 65535, &number) || !nat_start(address, (unsigned short)number)) {
            fprintf(stderr, "Cannot map TCP port %s to the same public NAT port.\n", port);
            net_close(&listener);
            net_cleanup();
            return 1;
        }
    }
    if (discover && !lan_udp(&discovery, !strncmp(address, "127.", 4) ? address : DEFAULT_BIND, 2222)) {
        fputs("LAN discovery unavailable on UDP 2222.\n", stderr);
        discover = 0;
    }
    printf("asshd listening on %s:%s (%s, password required, exec=%s, files in %s: %s)\n",
           address, port, encrypt ? ENC_NAME : "cleartext", exec_enabled ? "on" : "off",
           root ? "root" : "local drives, starting directory", root ? root : start);
    fflush(stdout);
    while (!lan_stopped()) {
        int role;
        if (nat && !nat_maintain()) {
            fputs("NAT lease expired.\n", stderr);
            break;
        }
        if (lan_stopped() || !net_wait(watch, 1 + discover, ready, nat ? 200 : -1)) break;
        if (lan_stopped()) break;
        if (discover && ready[1]) discovery_reply(&discovery, address, port, encrypt, nat);
        if (!ready[0] || lan_stopped()) continue;
        if (!net_accept(&listener, &client)) break;
        /* 1: another process serves this client, 2: this is that process. */
        role = host_session(&listener, &client, password);
        if (role != 1) serve(&client, password, encrypt, start, exec_enabled);
        net_close(&client);
        if (role == 2) return 0;
    }
    if (!lan_stopped()) fputs("Server listener stopped.\n", stderr);
    if (discover) net_close(&discovery);
    net_close(&listener);
    /* Only the listener owns the mapping. Keep networking initialized until
     * the gateway has had a chance to acknowledge deletion. */
    if (nat) nat_stop();
    net_cleanup();
    return lan_stopped() ? 0 : 1;
}
