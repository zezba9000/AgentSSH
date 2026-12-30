#ifndef ASSH_H
#define ASSH_H

#include <stddef.h>
#include <stdint.h>
#include "crypto.h"

#define ASSH_PORT "2222"
#define ASSH_VERSION "ASSH/1"
#define COMMAND_MAX 4096
#define OUTPUT_MAX 65536
/* Most bytes of command output in one OUT frame. */
#define STREAM_MAX 4096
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
int net_connect(Connection *c, const char *host, const char *port, int retry);
int net_listen(Connection *c, const char *address, const char *port);
int net_accept(Connection *listener, Connection *c);
int net_timeout(Connection *c, unsigned int milliseconds);
int net_read(Connection *c, char *data, int capacity);
int net_write(Connection *c, const char *data, size_t length);
void net_close(Connection *c);
/* Wait until a listed connection has data or was closed by its peer, setting
 * ready[i] for each. A negative time waits without limit. Returns 0 on error. */
int net_wait(Connection **connections, int count, int *ready, int milliseconds);
/* Monotonic time and shell input. An idle session has no unsolicited frames.
 * 1: stdin ready (including EOF), 0: timeout, -1: lost session. */
uint64_t net_millis(void);
int net_wait_input(Connection *server, int milliseconds);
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
/* Output of a command that is still running: 1 to STREAM_MAX bytes of text. */
int send_output(Connection *c, const char *text, size_t length);
/* 2: output of a running command, 1: success, 0: command error,
 * -1: connection/protocol failure. The last three end the command. */
int read_frame(Connection *c, char *text, size_t *length);
/* As read_frame, for a command that sends no output before its reply. */
int read_reply(Connection *c, char *output);

/* Joins the output of a running command into one reply of at most
 * OUTPUT_MAX bytes, keeping the newest text. */
typedef struct {
    char *text;
    size_t length;
    int truncated;
} OutputText;
void collect_output(OutputText *out, const char *data, size_t length);
/* Appends the final reply, such as [exit N], and terminates the text. */
void finish_output(OutputText *out, const char *reply);

/* Client: run one command or transfer. Output of a running command goes to
 * sink as it arrives and only the final reply to output. Without a sink,
 * output receives both. Returns as read_reply. */
typedef void (*OutputSink)(void *context, const char *text, size_t length);
int request(Connection *c, const char *command, char *output, OutputSink sink,
            void *context);
/* 0: not a transfer, 1: pull, 2: push. Sets *args to the text after the verb. */
int transfer_command(const char *command, const char **args);
/* Client: called between the chunks of a transfer when set, so one event
 * loop can keep serving other requests. */
extern void (*transfer_idle)(void);

/* Server command interpreter and platform filesystem adapter. */
typedef struct {
    char cwd[PATH_CAP];
    int encrypted;
    int exec_enabled;
} Session;

/* No explicit root: start at the host working directory. Adapters resolve
 * paths relative to each session, never by changing the process directory.
 * A session path is written the way the host writes paths, such as /home/me
 * or C:\Users\me. Only the adapter reads its parts: shared code passes it on
 * whole, and the os command tells a client which notation to expect. */
int fs_init(const char *root, char *start);
int fs_resolve(const char *cwd, const char *arg, char *path);
/* The path of one entry that fs_list reported in directory. */
int fs_child(const char *directory, const char *name, char *path);
int fs_directory(const char *path);
int fs_list(const char *path, char *output);
int fs_cat(const char *path, char *output);
int execute(Connection *client, Session *session, const char *command, char *output);

/* Server only: run one command line through the host's native shell
 * (/bin/sh -c or cmd.exe /C), starting in cwd, with the server account's
 * rights, no input and no ASSH_PASSWORD. The combined stdout and stderr go to
 * the client as they are written. Returns 1 for exit status 0, 0 with
 * [exit N] in output otherwise, and -1 if the client disconnects first, in
 * which case the command is terminated. */
int host_exec(Connection *client, const char *cwd, const char *command, char *output);
/* Resolve a directory as the host shell would, following links and expanding
 * ~ (Linux and macOS) or %VARIABLES% (Windows). Used when fs_directory rejects a path. */
int host_chdir(const char *cwd, const char *arg, char *path);
/* The os command: describe the server's system as name=value lines, so a
 * client knows which commands and path notation it accepts. */
#define OS_FORMAT "os=%s\nname=%s\nversion=%s\narch=%s\nshell=%s\nseparator=%s"
int host_os(char *output);

/* Shared by the host_exec adapters. Sends output to the client as text,
 * holding back a UTF-8 character that is split across two reads. */
#define EXEC_CHUNK (STREAM_MAX - 3)
typedef struct {
    Connection *client;
    char text[STREAM_MAX + 1];
    size_t held;
    int failed; /* The client is gone: stop the command. */
} ExecStream;
/* data holds at most EXEC_CHUNK bytes. */
void exec_stream(ExecStream *out, const char *data, size_t length);
/* Sends what is left and makes the final reply. Returns as host_exec. */
int exec_finish(ExecStream *out, unsigned long status, char *output);

/* Server only. Each session runs in its own process where the host has
 * them, so a long command does not hold up other clients: Linux and macOS
 * fork, and Windows starts another asshd. Returns 1 when another process took the
 * client, 2 in that process (fork), and 0 when this process must serve the
 * client itself. A port without processes always returns 0 and so handles
 * one session at a time. */
int host_session(Connection *listener, Connection *client, const char *password);
/* Windows session process: take over the client that host_session passed. */
int host_adopt(const char *handle, Connection *client, char *password);

/* Creates one directory. Succeeds if it already exists. */
int fs_mkdir(const char *path);

/* Binary transfers. A destination is staged until fs_finish(..., 1). */
enum { TRANSFER_READ, TRANSFER_CREATE, TRANSFER_REPLACE };
typedef struct TransferFile TransferFile;
TransferFile *fs_open_transfer(const char *path, int mode);
int fs_read_chunk(TransferFile *file, char *data, int capacity);
int fs_write_chunk(TransferFile *file, const char *data, int length);
int fs_finish(TransferFile *file, int commit);
/* Sends READY when needed. Caller logs and sends the final reply. */
int server_transfer(Connection *client, const char *cwd, const char *command, char *output);

/* Client only. */
typedef struct {
    const char *host, *port, *password;
    int encrypt;
} Login;
int open_session(Connection *server, const Login *login, int retry);
/* Schedule a fresh login only. Never retain a command for replay. */
uint64_t retry_later(void);
int retry_wait(uint64_t deadline);
void reconnected(void);
void display_reply(int ok, const char *output);
/* Prints the output of a running command as it arrives (an OutputSink). */
typedef struct {
    int written, carriage, newline;
} Display;
void display_output(void *context, const char *text, size_t length);
/* Ends the output and prints the final reply. */
void display_end(Display *display, int ok, const char *output);
int http_serve(const Login *login, const char *http_port);

#endif
