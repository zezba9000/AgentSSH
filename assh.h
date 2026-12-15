#ifndef ASSH_H
#define ASSH_H

#include <stddef.h>
#include <stdint.h>
#include "crypto.h"

#define ASSH_PORT "2222"
#define ASSH_VERSION "ASSH/1"
#define COMMAND_MAX 4096
#define OUTPUT_MAX 65536
#define PATH_CAP 1024

/* The platform owns the socket handle. A reader can span TCP packets or
 * retain the start of the next frame after a newline. */
typedef struct {
    uintptr_t handle;
    char buffer[ENC_MAX];
    size_t start, end;
    int encrypted;
    RecordKey tx, rx;
} Connection;

int net_init(void);
void net_cleanup(void);
int net_connect(Connection *c, const char *host, const char *port);
int net_listen(Connection *c, const char *address, const char *port);
int net_accept(Connection *listener, Connection *c);
int net_timeout(Connection *c, unsigned int milliseconds);
int net_read(Connection *c, char *data, int capacity);
int net_write(Connection *c, const char *data, size_t length);
void net_close(Connection *c);
int random_bytes(uint8_t *data, size_t length);

/* AgentSSH transport only. HTTP continues to use ordinary loopback TCP. */
int start_encryption(Connection *c, const char *password, int server);
int transport_read(Connection *c);
int transport_write(Connection *c, const char *data, size_t length);

/* Read ASSH_PASSWORD or prompt on a terminal, never from piped commands. */
const char *read_password(const char *prompt);

/* Shared framing and text validation. */
int read_line(Connection *c, char *line, size_t capacity);
int read_bytes(Connection *c, char *data, size_t length);
int send_line(Connection *c, const char *line);
int parse_number(const char *s, unsigned int max, unsigned int *number);
int valid_port(const char *s);
int valid_text(const char *data, size_t length, int multiline);
int valid_line(const char *line);
/* Rewrite data in place as valid multiline UTF-8 text, replacing any stray or
 * malformed byte with '?'. Terminates output with a NUL at the new length. */
void make_text(char *data, size_t *length);
int client_handshake(Connection *c, const char *password, int encrypt);
int server_handshake(Connection *c, const char *password, int encrypt);
int send_reply(Connection *c, int ok, const char *output);
/* 1: success, 0: command error, -1: connection/protocol failure. */
int read_reply(Connection *c, char *output);
int request(Connection *c, const char *command, char *output);

/* Server command interpreter and platform filesystem adapter. */
typedef struct {
    char cwd[PATH_CAP];
    int encrypted;
    int exec_enabled;
} Session;

/* No explicit root: start at the host working directory. Adapters resolve
 * paths relative to each session, never by changing the process directory. */
int fs_init(const char *root, char *start);
int fs_resolve(const char *cwd, const char *arg, char *path);
int fs_directory(const char *path);
int fs_list(const char *path, char *output);
int fs_cat(const char *path, char *output);
int execute(Connection *client, Session *session, const char *command, char *output);

/* Server only: run one command line through the host's native shell
 * (/bin/sh -c or cmd.exe /C), starting in cwd, with the server account's
 * rights, no input and no ASSH_PASSWORD. The reply is the combined stdout
 * and stderr. Returns 1 for exit status 0, 0 otherwise, and -1 if the client
 * disconnects first, in which case the command is terminated. */
int host_exec(Connection *client, const char *cwd, const char *command, char *output);
/* Resolve a directory as the host shell would, following links and expanding
 * ~ (Linux) or %VARIABLES% (Windows). Used when fs_directory rejects a path. */
int host_chdir(const char *cwd, const char *arg, char *path);

/* Shared by the host_exec adapters. Keeps the newest 64 KiB of output. */
typedef struct {
    char *text;
    size_t length;
    int truncated;
} ExecOutput;
void exec_collect(ExecOutput *out, const char *data, size_t length);
/* Makes the reply text and reports the exit status of a failed command. */
int exec_finish(ExecOutput *out, unsigned long status);

/* Binary transfers. A destination is staged until fs_finish(..., 1). */
typedef struct TransferFile TransferFile;
TransferFile *fs_open_transfer(const char *path, int writing);
int fs_read_chunk(TransferFile *file, char *data, int capacity);
int fs_write_chunk(TransferFile *file, const char *data, int length);
int fs_finish(TransferFile *file, int commit);
/* Sends READY when needed. Caller logs and sends the final reply. */
int server_transfer(Connection *client, const char *cwd, const char *command, char *output);

/* Client only. */
void display_reply(int ok, const char *output);
int http_serve(Connection *server, const char *port);

#endif
