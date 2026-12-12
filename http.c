#include "assh.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define BODY_MAX (COMMAND_MAX * 6 + 128)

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

static void respond(Connection *web, const char *status, int ok, const char *text)
{
    static char json[OUTPUT_MAX * 2 + 64];
    char header[256];
    size_t n;
    strcpy(json, ok ? "{\"ok\":true,\"output\":\"" : "{\"ok\":false,\"output\":\"");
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
    snprintf(header, sizeof(header),
             "HTTP/1.1 %s\r\nContent-Type: application/json; charset=utf-8\r\n"
             "Content-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
             status, (unsigned int)n);
    if (net_write(web, header, strlen(header))) net_write(web, json, n);
}

static int read_command(Connection *web, const char *port, char *command)
{
    char line[4096], body[BODY_MAX + 1];
    int post, host = 0, json = 0, have_length = 0, expect = 0;
    unsigned int length = 0, i;
    if (!read_line(web, line, sizeof(line))) return 0;
    post = !strcmp(line, "POST /command HTTP/1.1");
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
            if (json || !equal_ci(trim(value), "application/json")) return 0;
            json = 1;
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
    if (!json || !length) return 0;
    if (expect && !net_write(web, "HTTP/1.1 100 Continue\r\n\r\n", 25)) return 0;
    if (!read_bytes(web, body, length) || memchr(body, 0, length)) return 0;
    body[length] = '\0';
    return decode_command(body, command);
}

int http_serve(Connection *server, const char *port)
{
    Connection listener, web;
    char command[COMMAND_MAX + 1];
    static char output[OUTPUT_MAX + 1];
    if (!net_listen(&listener, "127.0.0.1", port)) {
        fprintf(stderr, "Cannot listen on 127.0.0.1:%s.\n", port);
        return 1;
    }
    printf("AgentSSH HTTP API: http://127.0.0.1:%s (Ctrl+C to stop)\n", port);
    fflush(stdout);
    while (net_accept(&listener, &web)) {
        int ok = 0;
        if (!net_timeout(&web, 10000) || !read_command(&web, port, command)) {
            respond(&web, "400 Bad Request", 0, "Invalid AgentSSH HTTP request.");
        } else {
            printf("assh> %s\n", command);
            fflush(stdout);
            ok = request(server, command, output);
            if (ok < 0) {
                respond(&web, "502 Bad Gateway", 0, "AgentSSH connection failed.");
            } else {
                display_reply(ok, output);
                respond(&web, ok ? "200 OK" : "422 Unprocessable Content", ok, output);
            }
        }
        net_close(&web);
        if (ok < 0) break;
    }
    net_close(&listener);
    fputs("AgentSSH connection or HTTP listener failed.\n", stderr);
    return 1;
}
