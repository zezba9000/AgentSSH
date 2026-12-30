#include "assh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BODY_MAX (COMMAND_MAX * 6 + 128)
/* Requests that can run at once, each on its own AgentSSH session. */
#define SESSIONS 16
/* Seconds a connected HTTP client has to send its request. */
#define REQUEST_WAIT 10

/* PENDING waits for the HTTP request, RUNNING for the server's next frame.
 * BUSY is inside a blocking step: logging in, a transfer or its reply. */
enum { IDLE, PENDING, BUSY, RUNNING };

typedef struct {
    Connection server, web;
    int connected; /* server is a logged-in session, kept for the next request */
    int state;
    int stream; /* POST /stream */
    time_t accepted;
    char cwd[PATH_CAP]; /* where the server session is */
    char command[COMMAND_MAX + 1];
    char *output; /* OUTPUT_MAX + 1 bytes once used */
    OutputText collected;
    Display display;
} Slot;

static Slot slots[SESSIONS];
static Connection listener;
/* Every request starts in this directory. A cd request moves it. */
static char cwd[PATH_CAP];
static const Login *login;
static const char *web_port;
static uint64_t retry_at;
/* Counts pump() calls, so an outer call can tell that a nested one ran. */
static unsigned int passes;

static int equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a++) != tolower((unsigned char)*b++)) return 0;
    }
    return *a == *b;
}

static char *trim(char *s)
{
    size_t n;
    s += strspn(s, " \t");
    n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    return s;
}

static int local_host(char *value, const char *port)
{
    char *colon = strchr(value, ':');
    if (colon) {
        *colon++ = '\0';
        if (strcmp(colon, port)) return 0;
    } else if (strcmp(port, "80")) return 0;
    return !strcmp(value, "127.0.0.1") || equal_ci(value, "localhost");
}

static int hex4(const char **p, unsigned int *value)
{
    unsigned int i, n = 0;
    for (i = 0; i < 4; ++i) {
        int ch = tolower((unsigned char)**p);
        if (ch >= '0' && ch <= '9') n = n * 16 + (ch - '0');
        else if (ch >= 'a' && ch <= 'f') n = n * 16 + (ch - 'a' + 10);
        else return 0;
        ++*p;
    }
    *value = n;
    return 1;
}

/* Decode a JSON unicode escape into at most four UTF-8 bytes. */
static int unicode_escape(const char **p, char *out)
{
    unsigned int code, low;
    if (!hex4(p, &code) || code < 32) return 0;
    if (code >= 0xd800 && code <= 0xdbff) {
        if (strncmp(*p, "\\u", 2)) return 0;
        *p += 2;
        if (!hex4(p, &low) || low < 0xdc00 || low > 0xdfff) return 0;
        code = 0x10000 + (code - 0xd800) * 1024 + low - 0xdc00;
    } else if (code >= 0xdc00 && code <= 0xdfff) return 0;
    if (code < 0x80) {
        out[0] = (char)code;
        return 1;
    }
    if (code < 0x800) {
        out[0] = (char)(0xc0 | (code >> 6));
        out[1] = (char)(0x80 | (code & 63));
        return 2;
    }
    if (code < 0x10000) {
        out[0] = (char)(0xe0 | (code >> 12));
        out[1] = (char)(0x80 | ((code >> 6) & 63));
        out[2] = (char)(0x80 | (code & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | (code >> 18));
    out[1] = (char)(0x80 | ((code >> 12) & 63));
    out[2] = (char)(0x80 | ((code >> 6) & 63));
    out[3] = (char)(0x80 | (code & 63));
    return 4;
}

static const char *skip_space(const char *s)
{
    return s + strspn(s, " \r\n\t");
}

/* Deliberately accept only a single string field, with no extra keys. */
static int decode_command(const char *body, char *command)
{
    const char *p = skip_space(body);
    size_t n = 0;
    if (*p++ != '{') return 0;
    p = skip_space(p);
    if (strncmp(p, "\"command\"", 9)) return 0;
    p = skip_space(p + 9);
    if (*p++ != ':') return 0;
    p = skip_space(p);
    if (*p++ != '"') return 0;
    while (*p && *p != '"') {
        if (n == COMMAND_MAX) return 0;
        if (*p == '\\') {
            ++p;
            if (*p == 'u') {
                char bytes[4];
                int count;
                ++p;
                count = unicode_escape(&p, bytes);
                if (!count || n + count > COMMAND_MAX) return 0;
                memcpy(command + n, bytes, count);
                n += count;
                continue;
            }
            if (*p != '"' && *p != '\\' && *p != '/') return 0;
        }
        command[n++] = *p++;
    }
    command[n] = '\0';
    if (*p++ != '"') return 0;
    p = skip_space(p);
    return *p == '}' && !*skip_space(p + 1) && valid_line(command);
}

static char json[OUTPUT_MAX * 2 + 64];

/* Writes {"ok":...,"output":"..."}. A negative ok leaves that field out. */
static size_t write_json(int ok, const char *text)
{
    size_t n;
    strcpy(json, ok < 0 ? "{\"output\":\"" :
                 ok ? "{\"ok\":true,\"output\":\"" : "{\"ok\":false,\"output\":\"");
    n = strlen(json);
    /* Protocol text has already been validated: only CR, LF and TAB are
     * allowed below ASCII space. */
    while (*text) {
        char ch = *text++;
        if (ch == '"' || ch == '\\' || ch == '\r' || ch == '\n' || ch == '\t') {
            json[n++] = '\\';
            if (ch == '\r') ch = 'r';
            if (ch == '\n') ch = 'n';
            if (ch == '\t') ch = 't';
        }
        json[n++] = ch;
    }
    json[n++] = '"';
    json[n++] = '}';
    return n;
}

static void respond(Connection *web, const char *status, int ok, const char *text)
{
    char header[256];
    size_t n = write_json(ok, text);
    snprintf(header, sizeof(header),
             "HTTP/1.1 %s\r\nContent-Type: application/json; charset=utf-8\r\n"
             "Content-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
             status, (unsigned int)n);
    if (net_write(web, header, strlen(header))) net_write(web, json, n);
}

/* POST /stream answers with one JSON object per line as output arrives,
 * each in its own HTTP chunk. The last one has the "ok" field. */
static const char stream_header[] =
    "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson; charset=utf-8\r\n"
    "Transfer-Encoding: chunked\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";

static int stream_event(Connection *web, int ok, const char *text)
{
    char size[16];
    size_t n = write_json(ok, text);
    json[n++] = '\n';
    snprintf(size, sizeof(size), "%x\r\n", (unsigned int)n);
    return net_write(web, size, strlen(size)) && net_write(web, json, n) &&
           net_write(web, "\r\n", 2);
}

/* 0: invalid, 1: GET /status or POST /command, 2: POST /stream. */
static int read_request(Connection *web, const char *port, char *command)
{
    static char line[4096], body[BODY_MAX + 1];
    int post, host = 0, typed = 0, have_length = 0, expect = 0;
    unsigned int length = 0, i;
    if (!read_line(web, line, sizeof(line))) return 0;
    post = !strcmp(line, "POST /command HTTP/1.1") ? 1 :
           !strcmp(line, "POST /stream HTTP/1.1") ? 2 : 0;
    if (!post && strcmp(line, "GET /status HTTP/1.1")) return 0;
    for (i = 0; i < 64; ++i) {
        char *value;
        if (!read_line(web, line, sizeof(line))) return 0;
        if (!*line) break;
        value = strchr(line, ':');
        if (!value || value == line) return 0;
        *value++ = '\0';
        if (strpbrk(line, " \r\t")) return 0;
        value = trim(value);
        if (equal_ci(line, "Host")) {
            if (host || !local_host(value, port)) return 0;
            host = 1;
        } else if (equal_ci(line, "Content-Length")) {
            if (have_length || !parse_number(value, BODY_MAX, &length)) return 0;
            have_length = 1;
        } else if (equal_ci(line, "Content-Type")) {
            value[strcspn(value, ";")] = '\0';
            if (typed || !equal_ci(trim(value), "application/json")) return 0;
            typed = 1;
        } else if (equal_ci(line, "Expect")) {
            if (!equal_ci(value, "100-continue")) return 0;
            expect = 1;
        } else if (equal_ci(line, "Transfer-Encoding") || equal_ci(line, "Origin")) {
            return 0;
        }
    }
    if (i == 64 || !host) return 0;
    if (!post) {
        strcpy(command, "status");
        return !length;
    }
    if (!typed || !length) return 0;
    if (expect && !net_write(web, "HTTP/1.1 100 Continue\r\n\r\n", 25)) return 0;
    if (!read_bytes(web, body, length) || memchr(body, 0, length)) return 0;
    body[length] = '\0';
    return decode_command(body, command) ? post : 0;
}

static void drop(Slot *s)
{
    if (s->connected) net_close(&s->server);
    s->connected = 0;
}

/* One working session is enough to keep the bridge online. Extra sessions
 * are replaced on demand, without a burst of simultaneous retry attempts. */
static void lost(Slot *s)
{
    int i;
    drop(s);
    for (i = 0; i < SESSIONS; ++i)
        if (slots[i].connected) return;
    if (!retry_at) retry_at = retry_later();
}

/* Sends the result and frees the slot. reply is the command's final reply,
 * which may be s->output. A negative ok is a lost AgentSSH connection. */
static void finish(Slot *s, int ok, const char *reply)
{
    if (ok < 0) reply = "AgentSSH connection failed.";
    display_end(&s->display, ok > 0, reply);
    if (s->stream) {
        if (stream_event(&s->web, ok > 0, reply)) net_write(&s->web, "0\r\n\r\n", 5);
    } else {
        finish_output(&s->collected, reply);
        respond(&s->web, ok > 0 ? "200 OK" : ok ? "502 Bad Gateway" :
                "422 Unprocessable Content", ok > 0, s->output);
    }
    net_close(&s->web);
    s->state = IDLE;
    if (ok < 0) lost(s);
}

/* The HTTP client went away. Closing the session stops its command. */
static void cancel(Slot *s)
{
    display_end(&s->display, 0, "HTTP client left. Command stopped.");
    net_close(&s->web);
    s->state = IDLE;
    drop(s);
}

/* A retry only authenticates and reads the new session's directory.
 * It never enters begin() or uses the previous request's command. */
static int connect_slot(Slot *s, int retry)
{
    if (!open_session(&s->server, login, retry)) return 0;
    if (!net_timeout(&s->server, 10000) ||
        request(&s->server, "pwd", s->output, NULL, NULL) != 1 ||
        strlen(s->output) >= PATH_CAP || !net_timeout(&s->server, 0)) {
        net_close(&s->server);
        fputs("AgentSSH connection failed.\n", stderr);
        return 0;
    }
    s->connected = 1;
    strcpy(s->cwd, s->output);
    if (!*cwd) strcpy(cwd, s->cwd);
    return 1;
}

/* Give the request a session that is in the shared directory.
 * 1: ready, 0: the reason is in s->output, -1: no connection. */
static int session(Slot *s)
{
    char line[PATH_CAP + 4];
    int ok;
    if (!s->connected && !connect_slot(s, 0)) return -1;
    if (!strcmp(s->cwd, cwd)) return 1;
    snprintf(line, sizeof(line), "cd %s", cwd);
    ok = request(&s->server, line, s->output, NULL, NULL);
    if (ok == 1) {
        strcpy(s->cwd, cwd);
    } else if (!ok) {
        /* Continue from where this session is, so later requests work. */
        strcpy(cwd, s->cwd);
        snprintf(s->output, PATH_CAP + 80,
                 "The working directory is no longer available. Now in %s", cwd);
    }
    return ok;
}

static int changes_directory(const char *command)
{
    const char *verb = command + strspn(command, " ");
    if (!strncmp(verb, "exec ", 5)) verb += 5 + strspn(verb + 5, " ");
    return !strncmp(verb, "cd", 2) && (!verb[2] || verb[2] == ' ');
}

/* The HTTP request has arrived: read it and send its command. */
static void begin(Slot *s)
{
    const char *args;
    int route = read_request(&s->web, web_port, s->command), ok;
    if (route && !s->output) s->output = malloc(OUTPUT_MAX + 1);
    if (!route || !s->output) {
        if (route) respond(&s->web, "503 Service Unavailable", 0, "Out of memory.");
        else respond(&s->web, "400 Bad Request", 0, "Invalid AgentSSH HTTP request.");
        net_close(&s->web);
        s->state = IDLE;
        return;
    }
    printf("assh> %s\n", s->command);
    fflush(stdout);
    if (retry_at) {
        const char *reason = "AgentSSH is reconnecting. Command not sent.";
        display_reply(0, reason);
        respond(&s->web, "503 Service Unavailable", 0, reason);
        net_close(&s->web);
        s->state = IDLE;
        return;
    }
    s->stream = route == 2;
    s->collected.text = s->output;
    s->collected.length = 0;
    s->collected.truncated = 0;
    memset(&s->display, 0, sizeof(s->display));
    if (s->stream && !net_write(&s->web, stream_header, sizeof(stream_header) - 1)) {
        net_close(&s->web);
        s->state = IDLE;
        return;
    }
    s->state = BUSY;
    ok = session(s);
    if (ok == 1 && transfer_command(s->command, &args)) {
        /* The file moves here. pump() runs between its chunks. */
        ok = request(&s->server, s->command, s->output, NULL, NULL);
    } else if (ok == 1) {
        if (send_line(&s->server, s->command)) {
            s->state = RUNNING;
            return;
        }
        ok = -1;
    }
    finish(s, ok, s->output);
}

/* The server sent a frame: more output, or the reply that ends the command. */
static void advance(Slot *s)
{
    static char frame[OUTPUT_MAX + 1];
    size_t length;
    int kind = read_frame(&s->server, frame, &length);
    if (kind == 2) {
        display_output(&s->display, frame, length);
        if (!s->stream) collect_output(&s->collected, frame, length);
        else if (!stream_event(&s->web, -1, frame)) cancel(s);
        return;
    }
    finish(s, kind, frame);
    if (kind == 1 && changes_directory(s->command)) {
        /* "cd build && make" is a shell line that moves nothing, so ask. */
        int ok = request(&s->server, "pwd", frame, NULL, NULL);
        if (ok < 0) {
            lost(s);
        } else if (ok && strlen(frame) < PATH_CAP) {
            strcpy(s->cwd, frame);
            strcpy(cwd, frame);
        }
    }
}

static int accept_request(void)
{
    Connection web;
    Slot *s = NULL;
    int i;
    if (!net_accept(&listener, &web)) return 0;
    /* Prefer a session that is logged in and already in the shared directory. */
    for (i = 0; i < SESSIONS; ++i) {
        Slot *t = &slots[i];
        if (t->state != IDLE) continue;
        if (!s || (t->connected && (!s->connected ||
                                    (!strcmp(t->cwd, cwd) && strcmp(s->cwd, cwd))))) s = t;
    }
    if (!s || !net_timeout(&web, 10000)) {
        respond(&web, "503 Service Unavailable", 0, "Too many requests are running.");
        net_close(&web);
        return 1;
    }
    s->web = web;
    s->state = PENDING;
    s->accepted = time(NULL);
    return 1;
}

/* One pass of the event loop: wait for the listener, an HTTP client or a
 * server session, then handle whatever is ready. There are no threads, so a
 * transfer calls this between chunks to keep the other requests moving. */
static int pump(int milliseconds)
{
    Connection *list[2 * SESSIONS + 1];
    Slot *owner[2 * SESSIONS + 1];
    int ready[2 * SESSIONS + 1], count = 1, i;
    unsigned int pass = ++passes;
    time_t now;
    if (retry_at) {
        int wait = retry_wait(retry_at);
        if (!wait) {
            /* No slot has a live server. Slot zero already has a buffer and
             * may have a pending HTTP header, but no running command. */
            if (connect_slot(&slots[0], 1)) {
                retry_at = 0;
                reconnected();
            } else {
                retry_at = retry_later();
            }
        }
        if (retry_at) {
            wait = retry_wait(retry_at);
            if (milliseconds < 0 || wait < milliseconds) milliseconds = wait;
        }
    }
    list[0] = &listener;
    owner[0] = NULL;
    for (i = 0; i < SESSIONS; ++i) {
        Slot *s = &slots[i];
        /* An idle server never sends data. Readability means closure or
         * a protocol error. Check it before a pending web request. */
        if (s->connected && (s->state == IDLE || s->state == PENDING)) {
            list[count] = &s->server;
            owner[count++] = s;
        }
        if (s->state != PENDING && s->state != RUNNING) continue;
        list[count] = &s->web;
        owner[count++] = s;
        if (s->state == PENDING) {
            /* Wake up to close a client that never sends its request. */
            if (milliseconds < 0 || milliseconds > 1000) milliseconds = 1000;
            continue;
        }
        list[count] = &s->server;
        owner[count++] = s;
        /* One packet or record can hold more than one frame. */
        if (s->server.start < s->server.end) milliseconds = 0;
    }
    if (!net_wait(list, count, ready, milliseconds)) return 0;
    now = time(NULL);
    /* A handler that runs a transfer pumps too. What this pass saw is then
     * out of date, so stop. */
    for (i = 1; i < count && pass == passes; ++i) {
        Slot *s = owner[i];
        if (list[i] == &s->server) {
            if (s->state == RUNNING && (ready[i] || s->server.start < s->server.end))
                advance(s);
            else if (s->connected && ready[i]) lost(s);
        } else if (s->state == PENDING) {
            if (ready[i]) begin(s);
            else if (now - s->accepted >= REQUEST_WAIT) {
                net_close(&s->web);
                s->state = IDLE;
            }
        } else if (s->state == RUNNING && ready[i]) {
            /* A waiting HTTP client sends nothing more, so it has left. */
            char extra[64];
            if (net_read(&s->web, extra, (int)sizeof(extra)) <= 0) cancel(s);
        }
    }
    return pass != passes || !ready[0] || accept_request();
}

static void idle(void)
{
    pump(0);
}

int http_serve(const Login *credentials, const char *http_port)
{
    login = credentials;
    web_port = http_port;
    /* Log in before listening, so a wrong password fails at startup. */
    slots[0].output = malloc(OUTPUT_MAX + 1);
    if (!slots[0].output || !connect_slot(&slots[0], 0)) return 1;
    if (!net_listen(&listener, "127.0.0.1", http_port)) {
        fprintf(stderr, "Cannot listen on 127.0.0.1:%s.\n", http_port);
        return 1;
    }
    transfer_idle = idle;
    printf("AgentSSH HTTP API: http://127.0.0.1:%s (Ctrl+C to stop)\n", http_port);
    fflush(stdout);
    while (pump(-1)) {}
    net_close(&listener);
    fputs("AgentSSH HTTP listener failed.\n", stderr);
    return 1;
}
