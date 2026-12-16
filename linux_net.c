#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "assh.h"

int net_init(void) { return 1; }
void net_cleanup(void) {}

static int attach(Connection *c, int fd)
{
    int on = 1;
    if (fd < 0) return 0;
    c->handle = (uintptr_t)fd;
    c->start = c->end = 0;
    c->encrypted = 0;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    return 1;
}

int net_connect(Connection *c, const char *host, const char *port)
{
    struct addrinfo hints = {0}, *addresses, *p;
    int connected = 0;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    if (!valid_port(port) || getaddrinfo(host, port, &hints, &addresses)) return 0;
    for (p = addresses; p; p = p->ai_next) {
        int fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            connected = attach(c, fd);
            break;
        }
        close(fd);
    }
    freeaddrinfo(addresses);
    return connected;
}

int net_listen(Connection *c, const char *address, const char *port)
{
    struct sockaddr_in addr = {0};
    unsigned int number;
    int fd, on = 1;
    if (!parse_number(port, 65535, &number) ||
        inet_pton(AF_INET, address, &addr.sin_addr) != 1) return 0;
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)number);
#ifdef __APPLE__
    /* Close the listening socket when a host command is executed. */
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC)) {
        if (fd >= 0) close(fd);
        return 0;
    }
#else
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
#endif
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) ||
        bind(fd, (struct sockaddr *)&addr, sizeof(addr)) || listen(fd, SOMAXCONN)) {
        close(fd);
        return 0;
    }
    c->handle = (uintptr_t)fd;
    return 1;
}

int net_accept(Connection *listener, Connection *c)
{
    int fd;
    do {
#ifdef __APPLE__
        fd = accept((int)listener->handle, NULL, NULL);
        if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC)) {
            close(fd);
            fd = -1;
            break;
        }
#else
        fd = accept4((int)listener->handle, NULL, NULL, SOCK_CLOEXEC);
#endif
    } while (fd < 0 && (errno == EINTR || errno == ECONNABORTED));
    return attach(c, fd);
}

int net_timeout(Connection *c, unsigned int milliseconds)
{
    struct timeval tv;
    tv.tv_sec = milliseconds / 1000;
    tv.tv_usec = (milliseconds % 1000) * 1000;
    return !setsockopt((int)c->handle, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) &&
           !setsockopt((int)c->handle, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

int net_read(Connection *c, char *data, int capacity)
{
    ssize_t n;
    do {
        n = recv((int)c->handle, data, (size_t)capacity, 0);
    } while (n < 0 && errno == EINTR);
    return (int)n;
}

int net_write(Connection *c, const char *data, size_t length)
{
    while (length) {
        /* A disconnected peer must not terminate the listener with SIGPIPE. */
        ssize_t n = send((int)c->handle, data, length, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        length -= (size_t)n;
    }
    return 1;
}

void net_close(Connection *c)
{
    close((int)c->handle);
    crypto_wipe(c, sizeof(*c));
}

/* At most 64 connections. */
int net_wait(Connection **connections, int count, int *ready, int milliseconds)
{
    struct pollfd fds[64];
    int i, n;
    if (count > 64) return 0;
    for (i = 0; i < count; ++i) {
        fds[i].fd = (int)connections[i]->handle;
        fds[i].events = POLLIN;
        fds[i].revents = 0;
    }
    do {
        n = poll(fds, (nfds_t)count, milliseconds);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return 0;
    /* POLLHUP and POLLERR also mean a read will not block. */
    for (i = 0; i < count; ++i) ready[i] = fds[i].revents != 0;
    return 1;
}
