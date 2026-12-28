/* Simulated router transport. This test never sends a network packet. */
#include "../lan.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int use_upnp, alternate, deletes, adds, fail, reply_kind;
static const char *xml;
static const char gateway[] = "192.168.2.1";

int lan_gateway(char *router, char *local)
{
    strcpy(router, gateway);
    strcpy(local, "192.168.2.8");
    return 1;
}
int lan_udp(Connection *c, const char *ip, unsigned short port)
{
    (void)c;
    assert(!strcmp(ip, "192.168.2.8") && !port);
    return 1;
}
int net_timeout(Connection *c, unsigned int ms) { (void)c; (void)ms; return 1; }
void net_close(Connection *c) { (void)c; }

int lan_send(Connection *c, const Endpoint *to, const char *data, int n)
{
    const unsigned char *p = (const unsigned char *)data;
    (void)c;
    if (to->port == 1900) {
        assert(use_upnp && !memcmp(data, "M-SEARCH ", 9));
        reply_kind = 2;
    } else {
        assert(!strcmp(to->ip, gateway) && to->port == 5351);
        assert(n == 12 && p[1] == 2 && p[4] == 8 && p[5] == 174);
        reply_kind = p[10] ? 1 : 0;
        if (reply_kind) {
            assert(p[6] == p[4] && p[7] == p[5]);
            if (!use_upnp) ++adds;
        } else {
            assert(!p[6] && !p[7]);
            ++deletes;
        }
    }
    return 1;
}

int lan_receive(Connection *c, Endpoint *peer, char *data, int cap)
{
    unsigned char p[16] = {0,130,0,0,0,0,0,1,8,174,8,174,0,0,14,16};
    (void)c;
    strcpy(peer->ip, gateway);
    if (reply_kind == 2)
        return snprintf(data, cap, "HTTP/1.1 200 OK\r\nLOCATION: http://%s:5678/root.xml\r\n\r\n", gateway);
    if (use_upnp) return -1;
    peer->port = 5351;
    if (alternate) p[11]++;
    if (!reply_kind) memset(p + 10, 0, 6);
    memcpy(data, p, sizeof(p));
    return sizeof(p);
}

int lan_connect(Connection *c, const Endpoint *peer)
{
    (void)c;
    assert(!strcmp(peer->ip, gateway) && peer->port == 5678);
    return 1;
}

int net_write(Connection *c, const char *data, size_t n)
{
    (void)c;
    (void)n;
    if (strstr(data, "GET /root.xml")) {
        xml = "HTTP/1.0 200 OK\r\n\r\n<root><service><serviceType>"
            "urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
            "<controlURL>/control</controlURL></service></root>";
    } else {
        assert(strstr(data, "POST /control ") && strstr(data, "<NewExternalPort>2222<"));
        if (strstr(data, "#AddPortMapping")) {
            assert(strstr(data, "<NewInternalPort>2222<") && strstr(data, "<NewInternalClient>192.168.2.8<"));
            ++adds;
        } else {
            assert(strstr(data, "#DeletePortMapping"));
            ++deletes;
        }
        xml = fail ? "HTTP/1.0 500 Failed\r\n\r\n" : strstr(data, "#AddPortMapping") ?
            "HTTP/1.0 200 OK\r\n\r\n<s:Envelope><u:AddPortMappingResponse/></s:Envelope>" :
            "HTTP/1.0 200 OK\r\n\r\n<s:Envelope><u:DeletePortMappingResponse/></s:Envelope>";
    }
    return 1;
}

int net_read(Connection *c, char *data, int cap)
{
    int n = (int)strlen(xml);
    (void)c;
    assert(n < cap);
    memcpy(data, xml, n);
    xml = "";
    return n;
}

int main(void)
{
    assert(!nat_start("127.0.0.1", 2222));
    assert(!nat_start("192.168.3.8", 2222));
    assert(nat_start("0.0.0.0", 2222) && nat_maintain());
    nat_stop();
    nat_stop(); /* Additional shutdown notifications must not delete twice. */
    assert(adds == 1 && deletes == 1);
    alternate = 1;
    assert(!nat_start("0.0.0.0", 2222));
    nat_stop();
    assert(adds == 2 && deletes == 2);
    use_upnp = 1;
    assert(nat_start("192.168.2.8", 2222));
    nat_stop();
    nat_stop();
    assert(adds == 3 && deletes == 3);
    fail = 1;
    assert(!nat_start("0.0.0.0", 2222));
    nat_stop();
    assert(adds == 4 && deletes == 3);
    puts("Simulated NAT tests passed.");
    return 0;
}
