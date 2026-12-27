#include "lan.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static void clean(char *field)
{
    size_t n = strlen(field);
    make_text(field, &n);
    while (*field) {
        if ((unsigned char)*field < 32) *field = ' ';
        ++field;
    }
}

void discovery_reply(Connection *socket, const char *address, const char *port,
                     int encrypt, int mapped)
{
    static const char query[] = "ASSH-DISCOVER/1 ";
    static Machine m;
    static time_t second;
    static unsigned int count;
    char request[64], response[1024], local[16];
    Endpoint peer;
    time_t now;
    int n = lan_receive(socket, &peer, request, sizeof(request));
    if (n != sizeof(query) - 1 + 32 || memcmp(request, query, sizeof(query) - 1)) return;
    request[n] = 0;
    if (strspn(request + sizeof(query) - 1, "0123456789ABCDEF") != 32) return;
    now = time(NULL);
    if (now != second) { second = now; count = 0; }
    if (count >= 32) return;
    ++count;
    if (!lan_peer(address, peer.ip, local)) return;
    if (!m.name[0]) {
        static char description[OUTPUT_MAX + 1];
        machine_info(&m);
        if (host_os(description)) {
            char *name = strstr(description, "\nname=");
            if (name) {
                size_t size;
                name += 6;
                size = strcspn(name, "\r\n");
                if (size > 0 && size < sizeof(m.os)) {
                    memcpy(m.os, name, size);
                    m.os[size] = 0;
                }
            }
        }
        clean(m.name); clean(m.os); clean(m.cpu); clean(m.gpu);
        if (!m.name[0]) strcpy(m.name, "Unknown");
    }
    n = snprintf(response, sizeof(response),
        "ASSH-DEVICE/1\t%s\t%s\t%s\t%d\t%d\t%llu\t%s\t%s\t%s\t%s",
        request + sizeof(query) - 1, local, port, encrypt, mapped,
        (unsigned long long)m.ram, m.name, m.os, m.cpu, m.gpu);
    if (n > 0 && n < (int)sizeof(response)) lan_send(socket, &peer, response, n);
}
