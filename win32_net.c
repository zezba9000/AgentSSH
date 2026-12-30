#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <conio.h>

#include "assh.h"

int net_init(void)
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void net_cleanup(void)
{
    WSACleanup();
}

static int attach(Connection *c, SOCKET s)
{
    BOOL on = TRUE;
    if (s == INVALID_SOCKET) return 0;
    if (!SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0)) {
        closesocket(s);
        return 0;
    }
    c->handle = s;
    c->start = c->end = 0;
    c->encrypted = 0;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
    return 1;
}

/* Bound a retry on an unreachable network. Keep the normal blocking socket
 * for the handshake and commands, including commands with long silent runs. */
static int connect_retry(SOCKET s, const struct sockaddr *address, int length)
{
    u_long nonblocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonblocking)) return 0;
    if (connect(s, address, length)) {
        fd_set writable, failed;
        struct timeval timeout = {5, 0};
        if (WSAGetLastError() != WSAEWOULDBLOCK) return 0;
        FD_ZERO(&writable);
        FD_SET(s, &writable);
        failed = writable;
        if (select(0, NULL, &writable, &failed, &timeout) <= 0 || FD_ISSET(s, &failed)) return 0;
    }
    nonblocking = 0;
    return !ioctlsocket(s, FIONBIO, &nonblocking);
}

int net_connect(Connection *c, const char *host, const char *port, int retry)
{
    struct addrinfo hints = {0}, *addresses, *p;
    unsigned int number;
    int connected = 0;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (!parse_number(port, 65535, &number) ||
        getaddrinfo(host, NULL, &hints, &addresses)) return 0;
    for (p = addresses; p; p = p->ai_next) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) break;
        ((struct sockaddr_in *)p->ai_addr)->sin_port = htons((u_short)number);
        if (retry ? connect_retry(s, p->ai_addr, (int)p->ai_addrlen)
                  : connect(s, p->ai_addr, (int)p->ai_addrlen) == 0) {
            struct tcp_keepalive probes = {1, 30000, 5000};
            DWORD bytes;
            WSAIoctl(s, SIO_KEEPALIVE_VALS, &probes, sizeof(probes), NULL, 0, &bytes, NULL, NULL);
            connected = attach(c, s);
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(addresses);
    return connected;
}

int net_listen(Connection *c, const char *address, const char *port)
{
    struct sockaddr_in addr = {0};
    unsigned int number;
    SOCKET s;
    BOOL on = TRUE;
    if (!parse_number(port, 65535, &number) ||
        InetPtonA(AF_INET, address, &addr.sin_addr) != 1) return 0;
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)number);
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    if (!SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0) ||
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof(on)) ||
        bind(s, (struct sockaddr *)&addr, sizeof(addr)) || listen(s, SOMAXCONN)) {
        closesocket(s);
        return 0;
    }
    c->handle = s;
    return 1;
}

int net_accept(Connection *listener, Connection *c)
{
    return attach(c, accept(listener->handle, NULL, NULL));
}

int net_timeout(Connection *c, unsigned int milliseconds)
{
    DWORD ms = milliseconds;
    return !setsockopt(c->handle, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof(ms)) &&
           !setsockopt(c->handle, SOL_SOCKET, SO_SNDTIMEO, (const char *)&ms, sizeof(ms));
}

int net_read(Connection *c, char *data, int capacity)
{
    return recv(c->handle, data, capacity, 0);
}

int net_write(Connection *c, const char *data, size_t length)
{
    while (length) {
        int n = send(c->handle, data, (int)length, 0);
        if (n <= 0) return 0;
        data += n;
        length -= n;
    }
    return 1;
}

void net_close(Connection *c)
{
    closesocket(c->handle);
    crypto_wipe(c, sizeof(*c));
}

/* At most FD_SETSIZE (64) connections. */
int net_wait(Connection **connections, int count, int *ready, int milliseconds)
{
    struct timeval limit;
    fd_set readable;
    int i;
    FD_ZERO(&readable);
    for (i = 0; i < count; ++i) FD_SET((SOCKET)connections[i]->handle, &readable);
    limit.tv_sec = milliseconds / 1000;
    limit.tv_usec = (milliseconds % 1000) * 1000;
    if (select(0, &readable, NULL, NULL, milliseconds < 0 ? NULL : &limit) == SOCKET_ERROR)
        return 0;
    for (i = 0; i < count; ++i)
        ready[i] = FD_ISSET((SOCKET)connections[i]->handle, &readable) != 0;
    return 1;
}

uint64_t net_millis(void) { return GetTickCount64(); }

/* Winsock select cannot wait on a console or a redirected stdin pipe.
 * Check both in short slices without taking over console line editing. */
int net_wait_input(Connection *server, int milliseconds)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode, available;
    int console = GetConsoleMode(input, &mode);
    int pipe = GetFileType(input) == FILE_TYPE_PIPE;
    uint64_t start = net_millis();
    for (;;) {
        int ready, wait = 100;
        if (milliseconds >= 0) {
            int left = milliseconds - (int)(net_millis() - start);
            if (left <= 0) return 0;
            if (left < wait) wait = left;
        }
        if (console ? _kbhit() : !pipe ||
            !PeekNamedPipe(input, NULL, 0, NULL, &available, NULL) || available) return 1;
        if (server) {
            if (!net_wait(&server, 1, &ready, wait) || ready) return -1;
        } else Sleep((DWORD)wait);
    }
}
