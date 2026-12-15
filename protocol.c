#include "assh.h"

#include <stdio.h>
#include <string.h>

int parse_number(const char *s, unsigned int max, unsigned int *number)
{
    unsigned int value = 0;
    if (!*s) return 0;
    while (*s) {
        unsigned int digit = (unsigned int)(*s++ - '0');
        if (digit > 9 || value > max / 10 ||
            (value == max / 10 && digit > max % 10)) return 0;
        value = value * 10 + digit;
    }
    *number = value;
    return 1;
}

int valid_port(const char *s)
{
    unsigned int port;
    return parse_number(s, 65535, &port) && port != 0;
}

/* Keep terminal control characters and malformed UTF-8 out of both UIs. */
int valid_text(const char *data, size_t length, int multiline)
{
    size_t i = 0;
    while (i < length) {
        unsigned int ch = (unsigned char)data[i++];
        unsigned int extra, minimum;
        if (ch < 128) {
            if (multiline && (ch == '\t' || ch == '\r' || ch == '\n')) continue;
            if (ch < 32 || ch == 127) return 0;
            continue;
        }
        if (ch < 0xc2 || ch > 0xf4) return 0;
        if (ch < 0xe0) {
            extra = 1; minimum = 0x80; ch &= 0x1f;
        } else if (ch < 0xf0) {
            extra = 2; minimum = 0x800; ch &= 0x0f;
        } else {
            extra = 3; minimum = 0x10000; ch &= 0x07;
        }
        if (extra > length - i) return 0;
        while (extra--) {
            unsigned int byte = (unsigned char)data[i++];
            if ((byte & 0xc0) != 0x80) return 0;
            ch = (ch << 6) | (byte & 0x3f);
        }
        if (ch < minimum || ch > 0x10ffff || (ch >= 0xd800 && ch <= 0xdfff) ||
            (ch >= 0x80 && ch <= 0x9f)) return 0;
    }
    return 1;
}

int valid_line(const char *line)
{
    size_t n = strlen(line);
    return n > 0 && n <= COMMAND_MAX && valid_text(line, n, 0);
}

/* Shell output may hold control bytes or invalid UTF-8 the reply parser would
 * reject. Keep valid characters and replace each stray byte with '?'. */
void make_text(char *data, size_t *length)
{
    size_t i = 0, n = *length;
    while (i < n) {
        unsigned int ch = (unsigned char)data[i];
        unsigned int extra, minimum, code, j;
        int bad = 0;
        if (ch < 128) {
            if (ch != '\t' && ch != '\r' && ch != '\n' && (ch < 32 || ch == 127))
                data[i] = '?';
            ++i;
            continue;
        }
        if (ch < 0xc2 || ch > 0xf4) { data[i++] = '?'; continue; }
        if (ch < 0xe0) { extra = 1; minimum = 0x80; code = ch & 0x1f; }
        else if (ch < 0xf0) { extra = 2; minimum = 0x800; code = ch & 0x0f; }
        else { extra = 3; minimum = 0x10000; code = ch & 0x07; }
        if (extra > n - 1 - i) { data[i++] = '?'; continue; }
        for (j = 1; j <= extra; ++j) {
            unsigned int byte = (unsigned char)data[i + j];
            if ((byte & 0xc0) != 0x80) { bad = 1; break; }
            code = (code << 6) | (byte & 0x3f);
        }
        if (bad || code < minimum || code > 0x10ffff ||
            (code >= 0xd800 && code <= 0xdfff) || (code >= 0x80 && code <= 0x9f)) {
            data[i++] = '?';
            continue;
        }
        i += extra + 1;
    }
    data[n] = '\0';
    *length = n;
}

static int refill(Connection *c)
{
    int n = transport_read(c);
    if (n <= 0) return 0;
    c->start = 0;
    c->end = (size_t)n;
    return 1;
}

int read_line(Connection *c, char *line, size_t capacity)
{
    size_t used = 0;
    for (;;) {
        char ch;
        if (c->start == c->end && !refill(c)) return 0;
        ch = c->buffer[c->start++];
        if (ch == '\n') {
            if (used && line[used - 1] == '\r') --used;
            line[used] = '\0';
            return 1;
        }
        if (!ch || used + 1 >= capacity) return 0;
        line[used++] = ch;
    }
}

int read_bytes(Connection *c, char *data, size_t length)
{
    while (length) {
        size_t n;
        if (c->start == c->end && !refill(c)) return 0;
        n = c->end - c->start;
        if (n > length) n = length;
        memcpy(data, c->buffer + c->start, n);
        c->start += n;
        data += n;
        length -= n;
    }
    return 1;
}

int send_line(Connection *c, const char *line)
{
    char frame[COMMAND_MAX + 1];
    size_t n = strlen(line);
    if (n > COMMAND_MAX) return 0;
    memcpy(frame, line, n);
    frame[n] = '\n';
    return transport_write(c, frame, n + 1);
}

int client_handshake(Connection *c, const char *password, int encrypt)
{
    char greeting[64];
    if (!password || !valid_line(password)) return 0;
    if (encrypt) {
        if (!start_encryption(c, password, 0) ||
            !send_line(c, ASSH_VERSION " AUTH")) return 0;
    } else if (!read_line(c, greeting, sizeof(greeting)) ||
               strcmp(greeting, ASSH_VERSION " PASSWORD") ||
               !send_line(c, password)) return 0;
    return read_line(c, greeting, sizeof(greeting)) &&
           !strcmp(greeting, ASSH_VERSION " READY");
}

int server_handshake(Connection *c, const char *password, int encrypt)
{
    char supplied[COMMAND_MAX + 2];
    if (!password || !valid_line(password)) return 0;
    if (encrypt) {
        /* A valid first protected record proves possession of the key. */
        if (!start_encryption(c, password, 1) ||
            !read_line(c, supplied, sizeof(supplied)) ||
            strcmp(supplied, ASSH_VERSION " AUTH")) return 0;
    } else {
        if (!send_line(c, ASSH_VERSION " PASSWORD") ||
            !read_line(c, supplied, sizeof(supplied))) return 0;
        if (strcmp(supplied, password)) {
            send_line(c, ASSH_VERSION " DENIED");
            return 0;
        }
    }
    return send_line(c, ASSH_VERSION " READY");
}

int send_reply(Connection *c, int ok, const char *output)
{
    char header[32];
    size_t length = strlen(output);
    if (length > OUTPUT_MAX) return 0;
    snprintf(header, sizeof(header), "%s %u", ok ? "OK" : "ERR", (unsigned int)length);
    return send_line(c, header) && transport_write(c, output, length);
}

int send_output(Connection *c, const char *text, size_t length)
{
    char frame[STREAM_MAX + 16];
    int used;
    if (!length || length > STREAM_MAX) return 0;
    used = snprintf(frame, 16, "OUT %u\n", (unsigned int)length);
    memcpy(frame + used, text, length);
    return transport_write(c, frame, (size_t)used + length);
}

int read_frame(Connection *c, char *text, size_t *length)
{
    char header[32];
    const char *number = header + 4;
    unsigned int n, max = OUTPUT_MAX;
    int kind;
    if (!read_line(c, header, sizeof(header))) return -1;
    if (!strncmp(header, "OK ", 3)) {
        kind = 1;
        number = header + 3;
    } else if (!strncmp(header, "ERR ", 4)) {
        kind = 0;
    } else if (!strncmp(header, "OUT ", 4)) {
        kind = 2;
        max = STREAM_MAX;
    } else return -1;
    if (!parse_number(number, max, &n) || (kind == 2 && !n) ||
        !read_bytes(c, text, n) || !valid_text(text, n, 1)) return -1;
    text[n] = '\0';
    if (length) *length = n;
    return kind;
}

int read_reply(Connection *c, char *output)
{
    int kind = read_frame(c, output, NULL);
    return kind == 2 ? -1 : kind;
}

#define TRUNCATED_NOTE "[earlier output truncated]\n"
/* Leave room for the note above and a final reply such as [exit N]. */
#define COLLECT_CAP (OUTPUT_MAX - 64)

void collect_output(OutputText *out, const char *data, size_t length)
{
    if (length > COLLECT_CAP) {
        data += length - COLLECT_CAP;
        length = COLLECT_CAP;
    }
    if (out->length + length > COLLECT_CAP) {
        /* Build errors come last, so drop the oldest text a quarter at a time. */
        size_t drop = out->length + length - COLLECT_CAP;
        if (drop < COLLECT_CAP / 4) drop = COLLECT_CAP / 4;
        if (drop > out->length) drop = out->length;
        memmove(out->text, out->text + drop, out->length - drop);
        out->length -= drop;
        out->truncated = 1;
    }
    memcpy(out->text + out->length, data, length);
    out->length += length;
}

void finish_output(OutputText *out, const char *reply)
{
    char *text = out->text;
    size_t n = out->length, extra = strlen(reply);
    if (!n && !out->truncated) {
        /* No earlier output: the reply is the whole text. */
        memmove(text, reply, extra + 1);
        return;
    }
    /* Dropping old text can split a character. */
    make_text(text, &n);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) --n;
    if (out->truncated) {
        size_t note = sizeof(TRUNCATED_NOTE) - 1;
        /* Start at a whole line. */
        char *line = memchr(text, '\n', n);
        if (line && (size_t)(line + 1 - text) < n) {
            n -= (size_t)(line + 1 - text);
            memmove(text, line + 1, n);
        }
        memmove(text + note, text, n);
        memcpy(text, TRUNCATED_NOTE, note);
        n += note;
    }
    if (extra > OUTPUT_MAX - n - 1) extra = OUTPUT_MAX - n - 1;
    if (extra) {
        if (n) text[n++] = '\n';
        memcpy(text + n, reply, extra);
        n += extra;
    }
    make_text(text, &n);
}
