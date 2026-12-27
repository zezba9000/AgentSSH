#ifndef ASSH_LAN_H
#define ASSH_LAN_H

#include "assh.h"

/* IPv4 endpoints in dotted decimal and host byte order. */
typedef struct { char ip[16]; unsigned short port; } Endpoint;
typedef struct { char name[128], os[128], cpu[192], gpu[192]; uint64_t ram; } Machine;

void machine_info(Machine *m);
int lan_peer(const char *bind_ip, const char *peer, char *local);
int lan_gateway(char *router, char *local);
int lan_udp(Connection *socket, const char *ip, unsigned short port);
int lan_receive(Connection *socket, Endpoint *peer, char *data, int cap);
int lan_send(Connection *socket, const Endpoint *peer, const char *data, int length);
int lan_connect(Connection *socket, const Endpoint *peer);
void lan_watch_stop(void);
#ifndef _WIN32
void lan_after_fork(void);
#endif
int lan_stopped(void);
void discovery_reply(Connection *socket, const char *address, const char *port,
                     int encrypt, int mapped);
int nat_start(const char *address, unsigned short port);
int nat_maintain(void);
void nat_stop(void);

#endif
