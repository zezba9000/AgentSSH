#define _GNU_SOURCE
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/utsname.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#include <net/if.h>
#include <net/route.h>
#else
#include <sys/sysinfo.h>
#endif
#include "lan.h"

typedef int LanSocket;
typedef socklen_t LanLength;
#define BAD_SOCKET (-1)
static int private_socket(int s) { return !fcntl(s, F_SETFD, FD_CLOEXEC); }
static int nonblocking(int s, int mode) { return !fcntl(s, F_SETFL, mode ? O_NONBLOCK : 0); }
static int discovery_fd = -1;
#include "lan_socket.inc"

static volatile sig_atomic_t stopped;
static void on_stop(int sig) { (void)sig; stopped = 1; }
static int watching;
int lan_watch_stop(void)
{
    struct sigaction action = {0};
    sigset_t signals;
    action.sa_handler = on_stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL)) return 0;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    if (sigprocmask(SIG_UNBLOCK, &signals, NULL)) return 0;
    watching = 1;
    return 1;
}

/* The session and its macOS parent watcher must not keep the UDP socket
 * or inherit the listener's signal handlers for NAT cleanup. */
void lan_after_fork(void)
{
    if (discovery_fd >= 0) close(discovery_fd);
    if (watching) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
    }
}
int lan_stopped(void) { return stopped != 0; }

int lan_peer(const char *bind_ip, const char *peer, char *local)
{
    struct ifaddrs *list, *item;
    struct in_addr ip;
    int found = 0;
    if (inet_pton(AF_INET, peer, &ip) != 1 || getifaddrs(&list)) return 0;
    for (item = list; item; item = item->ifa_next) {
        struct sockaddr_in *a = (struct sockaddr_in *)item->ifa_addr;
        struct sockaddr_in *mask = (struct sockaddr_in *)item->ifa_netmask;
        if (!a || !mask || a->sin_family != AF_INET || !mask->sin_addr.s_addr ||
            ((a->sin_addr.s_addr ^ ip.s_addr) & mask->sin_addr.s_addr)) continue;
        if (!inet_ntop(AF_INET, &a->sin_addr, local, 16)) continue;
        if (!strcmp(bind_ip, "0.0.0.0") || !strcmp(bind_ip, local)) { found = 1; break; }
    }
    freeifaddrs(list);
    return found;
}

int lan_gateway(char *router, char *local)
{
    struct in_addr gateway = {0};
#ifdef __APPLE__
    int mib[] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY};
    size_t size, pos = 0;
    char *data;
    if (sysctl(mib, 6, NULL, &size, NULL, 0) || !(data = malloc(size))) return 0;
    if (!sysctl(mib, 6, data, &size, NULL, 0)) {
        while (pos + sizeof(struct rt_msghdr) <= size) {
            struct rt_msghdr *r = (struct rt_msghdr *)(data + pos);
            struct sockaddr_in *a = (struct sockaddr_in *)(r + 1);
            if (!r->rtm_msglen || pos + r->rtm_msglen > size) break;
            if (r->rtm_msglen >= sizeof(*r) + 2 * sizeof(*a) &&
                (r->rtm_addrs & 3) == 3 && a[0].sin_family == AF_INET &&
                !a[0].sin_addr.s_addr && a[1].sin_family == AF_INET) {
                gateway = a[1].sin_addr;
                break;
            }
            pos += r->rtm_msglen;
        }
    }
    free(data);
#else
    FILE *file = fopen("/proc/net/route", "r");
    char line[512];
    unsigned int dest, hop, flags, metric, best = ~0u;
    if (!file) return 0;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "%*s %x %x %x %*s %*s %u", &dest, &hop, &flags, &metric) == 4 &&
            !dest && (flags & 3) == 3 && metric < best) {
            gateway.s_addr = hop;
            best = metric;
        }
    }
    fclose(file);
#endif
    return gateway.s_addr && inet_ntop(AF_INET, &gateway, router, 16) &&
           lan_peer("0.0.0.0", router, local);
}

#ifndef __APPLE__
static int read_value(const char *path, const char *key, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    char line[512];
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, key, strlen(key))) {
            char *v = line + strlen(key);
            v += strspn(v, " \t:");
            v[strcspn(v, "\r\n")] = 0;
            if (!*v) continue;
            snprintf(out, cap, "%.*s", (int)cap - 1, v);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}
#endif

void machine_info(Machine *m)
{
    struct utsname host;
    if (gethostname(m->name, sizeof(m->name) - 1)) m->name[0] = 0;
    strcpy(m->gpu, "Unknown");
    strcpy(m->cpu, "Unknown");
    if (!uname(&host)) snprintf(m->cpu, sizeof(m->cpu), "%s", host.machine);
#ifdef __APPLE__
    size_t size = sizeof(m->cpu);
    strcpy(m->os, "macOS");
    sysctlbyname("machdep.cpu.brand_string", m->cpu, &size, NULL, 0);
    size = sizeof(m->ram);
    sysctlbyname("hw.memsize", &m->ram, &size, NULL, 0);
    if (!strncmp(m->cpu, "Apple M", 7)) strcpy(m->gpu, m->cpu);
#else
    struct sysinfo info;
    char vendor[32], device[32];
    strcpy(m->os, "Linux");
    if (!sysinfo(&info)) m->ram = (uint64_t)info.totalram * info.mem_unit;
    if (!read_value("/proc/cpuinfo", "model name", m->cpu, sizeof(m->cpu)))
        read_value("/proc/cpuinfo", "Hardware", m->cpu, sizeof(m->cpu));
    if (read_value("/sys/class/drm/card0/device/vendor", "", vendor, sizeof(vendor)) &&
        read_value("/sys/class/drm/card0/device/device", "", device, sizeof(device))) {
        const char *brand = !strcmp(vendor, "0x10de") ? "NVIDIA" :
                            !strcmp(vendor, "0x1002") ? "AMD" :
                            !strcmp(vendor, "0x8086") ? "Intel" : vendor;
        snprintf(m->gpu, sizeof(m->gpu), "%s %s", brand, device);
    }
#endif
}
