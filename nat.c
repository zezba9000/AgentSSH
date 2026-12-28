/* Listener-only IPv4 TCP lease. No discovery request or client command can
 * create a mapping. The OS adapter supplies the default gateway. */
#include "lan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LEASE 3600
static Endpoint router;
static char local[16], path[512], service[96];
static unsigned short port;
static time_t renew_at, expires;
static int pmp, active;
static char response[65536];

static unsigned int word(const unsigned char *p) { return p[0] * 256u + p[1]; }

/* NAT-PMP (RFC 6886). Deletion is keyed by private port and protocol.
 * A different public port is never advertised, even temporarily. */
static int pmp_request(int remove)
{
    unsigned char request[12] = {0, 2}, reply[32];
    Connection c;
    int i, result = 0;
    request[4] = (unsigned char)(port >> 8);
    request[5] = (unsigned char)port;
    if (!remove) {
        request[6] = request[4];
        request[7] = request[5];
        request[10] = LEASE >> 8;
        request[11] = LEASE & 255;
    }
    if (!lan_udp(&c, local, 0)) return 0;
    for (i = 0; i < 3; ++i) {
        Endpoint sender;
        unsigned int lifetime;
        if (!net_timeout(&c, 250u << i) ||
            !lan_send(&c, &router, (const char *)request, sizeof(request))) break;
        if (lan_receive(&c, &sender, (char *)reply, sizeof(reply)) != 16 ||
            strcmp(sender.ip, router.ip) || sender.port != router.port ||
            reply[0] || reply[1] != 130 || word(reply + 8) != port) continue;
        if (word(reply + 2)) break;
        lifetime = (word(reply + 12) << 16) | word(reply + 14);
        if (remove) result = !lifetime;
        else if (lifetime) {
            if (word(reply + 10) != port) {
                if (!pmp_request(1)) fputs("Cannot release alternate NAT port.\n", stderr);
                result = -1;
            } else {
                if (lifetime > LEASE) lifetime = LEASE;
                expires = time(NULL) + lifetime;
                renew_at = expires - lifetime / 2;
                result = 1;
            }
        }
        break;
    }
    net_close(&c);
    return result;
}

static int header(const char *line, const char *key)
{
    while (*key) {
        char ch = *line++;
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch != *key++) return 0;
    }
    return 1;
}

/* Accept only plain HTTP URLs on the selected gateway. In particular an
 * SSDP reply cannot redirect the listener to arbitrary network services. */
static int url(const char *value)
{
    unsigned int number = 80;
    size_t n;
    if (header(value, "http://")) {
        value += 7;
        n = strlen(router.ip);
        if (strncmp(value, router.ip, n)) return 0;
        value += n;
        if (*value == ':') {
            number = 0;
            while (*++value >= '0' && *value <= '9') {
                number = number * 10 + *value - '0';
                if (number > 65535) return 0;
            }
        }
        if (!number) return 0;
        router.port = (unsigned short)number;
    }
    if (*value != '/' || value[1] == '/') return 0;
    n = strcspn(value, "\r\n<");
    if (n >= sizeof(path) || strcspn(value, " \t") < n) return 0;
    memcpy(path, value, n);
    path[n] = 0;
    return 1;
}

static char *http(const char *request)
{
    Connection c;
    int used = 0;
    char *body = NULL;
    time_t deadline = time(NULL) + 5;
    if (!lan_connect(&c, &router)) return NULL;
    if (net_write(&c, request, strlen(request))) {
        while (used < (int)sizeof(response) - 1 && time(NULL) < deadline) {
            int n = net_read(&c, response + used, (int)sizeof(response) - 1 - used);
            if (n <= 0) break;
            used += n;
            response[used] = 0;
            body = strstr(response, "\r\n\r\n");
            if (body && (strstr(body, "</root>") || strstr(body, ":Envelope>"))) break;
        }
    }
    net_close(&c);
    if (!body || strncmp(response, "HTTP/1.", 7) || strncmp(response + 8, " 200 ", 5)) return NULL;
    return body + 4;
}

static int describe(void)
{
    char request[640], *xml, *end;
    const char *types[] = {"WANIPConnection:1", "WANIPConnection:2", "WANPPPConnection:1"};
    size_t i;
    snprintf(request, sizeof(request),
        "GET %s HTTP/1.0\r\nHost: %s:%u\r\nConnection: close\r\n\r\n", path, router.ip, router.port);
    xml = http(request);
    if (!xml) return 0;
    while ((xml = strstr(xml, "<service>")) && (end = strstr(xml, "</service>"))) {
        char *control;
        *end = 0;
        control = strstr(xml, "<controlURL>");
        if (control) {
            for (i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
                snprintf(service, sizeof(service), "urn:schemas-upnp-org:service:%s", types[i]);
                if (strstr(xml, service)) {
                    char *v = control + strlen("<controlURL>");
                    v += strspn(v, " \t\r\n");
                    if (*v != '/' && !header(v, "http://")) {
                        char *base = strrchr(path, '/');
                        size_t n = strcspn(v, "< \r\n\t");
                        if (!base || !n || (size_t)(base - path) + 1 + n >= sizeof(path)) return 0;
                        memcpy(base + 1, v, n);
                        base[n + 1] = 0;
                        return 1;
                    }
                    return url(v);
                }
            }
        }
        xml = end + 1;
    }
    return 0;
}

static int upnp_find(void)
{
    const Endpoint group = {"239.255.255.250", 1900};
    static const char search[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\nMX: 1\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
    Connection c;
    int i, found = 0;
    if (!lan_udp(&c, local, 0)) return 0;
    if (net_timeout(&c, 1600) && lan_send(&c, &group, search, sizeof(search) - 1)) {
        for (i = 0; i < 12 && !found; ++i) {
            Endpoint sender;
            char buf[4096], *line;
            int n = lan_receive(&c, &sender, buf, sizeof(buf) - 1);
            if (n < 1) break;
            if (strcmp(sender.ip, router.ip)) continue;
            buf[n] = 0;
            for (line = buf; line; line = strchr(line, '\n')) {
                if (*line == '\n') ++line;
                if (header(line, "location:")) {
                    line += 9;
                    found = url(line + strspn(line, " \t"));
                    break;
                }
            }
        }
    }
    net_close(&c);
    return found && describe();
}

static int upnp_request(int remove)
{
    const char *action = remove ? "DeletePortMapping" : "AddPortMapping";
    char extra[512] = "", body[1536], request[2560];
    int n;
    if (!remove)
        snprintf(extra, sizeof(extra),
            "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%s</NewInternalClient>"
            "<NewEnabled>1</NewEnabled><NewPortMappingDescription>AgentSSH</NewPortMappingDescription>"
            "<NewLeaseDuration>%d</NewLeaseDuration>", port, local, LEASE);
    n = snprintf(body, sizeof(body),
        "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"%s\">"
        "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort>"
        "<NewProtocol>TCP</NewProtocol>%s</u:%s></s:Body></s:Envelope>", action, service, port, extra, action);
    snprintf(request, sizeof(request),
        "POST %s HTTP/1.0\r\nHost: %s:%u\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
        "SOAPAction: \"%s#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
        path, router.ip, router.port, service, action, n, body);
    {
        char *reply = http(request);
        if (!reply || !strstr(reply, remove ? "DeletePortMappingResponse" : "AddPortMappingResponse"))
            return 0;
    }
    renew_at = time(NULL) + LEASE / 2;
    expires = renew_at + LEASE / 2;
    return 1;
}

int nat_start(const char *address, unsigned short number)
{
    int result;
    if (!strncmp(address, "127.", 4) || !lan_gateway(router.ip, local) ||
        (strcmp(address, "0.0.0.0") && strcmp(address, local))) return 0;
    port = number;
    router.port = 5351;
    result = pmp_request(0);
    if (result < 0) return 0;
    pmp = result;
    active = pmp || (upnp_find() && upnp_request(0));
    return active;
}

int nat_maintain(void)
{
    time_t now = time(NULL);
    if (!active || now < renew_at) return 1;
    if (pmp) {
        int result = pmp_request(0);
        if (result < 0) { active = 0; return 0; }
        if (result == 1) return 1;
    } else if (upnp_request(0)) return 1;
    renew_at = now + 15;
    if (renew_at > expires) renew_at = expires;
    return now < expires;
}

void nat_stop(void)
{
    if (!active) return;
    active = 0;
    fprintf(stderr, "Removing NAT mapping for TCP port %u...\n", (unsigned int)port);
    if (pmp ? pmp_request(1) : upnp_request(1))
        fputs("NAT mapping removed.\n", stderr);
    else
        fputs("Cannot confirm NAT mapping removal.\n", stderr);
}
