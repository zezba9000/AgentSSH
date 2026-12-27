/* BSD sockets shared by the Winsock and POSIX LAN adapters only. */
static int endpoint_address(const Endpoint *peer, struct sockaddr_in *addr)
{
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = htons(peer->port);
    return inet_pton(AF_INET, peer->ip, &addr->sin_addr) == 1;
}

int lan_udp(Connection *c, const char *ip, unsigned short port)
{
    struct sockaddr_in addr = {0};
    int on = 1;
    LanSocket s;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) return 0;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == BAD_SOCKET) return 0;
    c->handle = (uintptr_t)s;
    /* All instances on one host need to see the broadcast. */
    if (!private_socket(s) || (port && setsockopt(s, SOL_SOCKET,
#ifdef __APPLE__
        SO_REUSEPORT,
#else
        SO_REUSEADDR,
#endif
        (const char *)&on, sizeof(on))) ||
        bind(s, (struct sockaddr *)&addr, sizeof(addr))) {
        net_close(c);
        return 0;
    }
#ifndef _WIN32
    if (port) discovery_fd = s;
#endif
    return 1;
}

int lan_receive(Connection *c, Endpoint *peer, char *data, int cap)
{
    struct sockaddr_in addr;
    LanLength size = sizeof(addr);
    int n = (int)recvfrom((LanSocket)c->handle, data, cap, 0, (struct sockaddr *)&addr, &size);
    if (n < 1 || !inet_ntop(AF_INET, &addr.sin_addr, peer->ip, sizeof(peer->ip))) return -1;
    peer->port = ntohs(addr.sin_port);
    return n;
}

int lan_send(Connection *c, const Endpoint *peer, const char *data, int length)
{
    struct sockaddr_in addr;
    return endpoint_address(peer, &addr) &&
        sendto((LanSocket)c->handle, data, length, 0, (struct sockaddr *)&addr, sizeof(addr)) == length;
}

/* Bound the connect phase as well as reads from the router. */
int lan_connect(Connection *c, const Endpoint *peer)
{
    struct sockaddr_in addr;
    LanSocket s;
    int error = 0;
    LanLength size = sizeof(error);
    fd_set write_set;
    struct timeval wait = {2, 0};
    if (!endpoint_address(peer, &addr)) return 0;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == BAD_SOCKET) return 0;
    c->handle = (uintptr_t)s;
    if (!private_socket(s) || !nonblocking(s, 1)) goto failed;
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr))) {
#ifndef _WIN32
        if (s >= FD_SETSIZE) goto failed;
#endif
        FD_ZERO(&write_set);
        FD_SET(s, &write_set);
        if (select((int)s + 1, NULL, &write_set, NULL, &wait) != 1 ||
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &size) || error) goto failed;
    }
    if (nonblocking(s, 0) && net_timeout(c, 2000)) return 1;
failed:
    net_close(c);
    return 0;
}
