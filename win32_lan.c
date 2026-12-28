#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lan.h"

typedef SOCKET LanSocket;
typedef int LanLength;
#define BAD_SOCKET INVALID_SOCKET
static int private_socket(SOCKET s) { return SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0); }
static int nonblocking(SOCKET s, u_long mode) { return !ioctlsocket(s, FIONBIO, &mode); }
#include "lan_socket.inc"

static volatile LONG stopped;
static BOOL WINAPI on_stop(DWORD event)
{
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT) return FALSE;
    InterlockedExchange(&stopped, 1);
    /* Windows terminates a closing console when this callback returns. */
    if (event == CTRL_CLOSE_EVENT) Sleep(4500);
    return TRUE;
}
int lan_watch_stop(void)
{
    /* A parent can pass down an instruction to ignore Ctrl+C. Install our
     * handler before enabling delivery, and leave socket I/O to the listener. */
    return SetConsoleCtrlHandler(on_stop, TRUE) && SetConsoleCtrlHandler(NULL, FALSE);
}
int lan_stopped(void) { return InterlockedCompareExchange(&stopped, 0, 0) != 0; }

static int interface_address(DWORD index, const char *bind_ip, DWORD peer, char *local)
{
    PMIB_IPADDRTABLE table;
    ULONG length = 0;
    DWORD i;
    int found = 0;
    if (GetIpAddrTable(NULL, &length, FALSE) != ERROR_INSUFFICIENT_BUFFER) return 0;
    table = malloc(length);
    if (!table) return 0;
    if (!GetIpAddrTable(table, &length, FALSE)) {
        for (i = 0; i < table->dwNumEntries; ++i) {
            MIB_IPADDRROW *row = &table->table[i];
            if (!row->dwAddr || !row->dwMask || (index && row->dwIndex != index)) continue;
            if ((row->dwAddr ^ peer) & row->dwMask) continue;
            if (!inet_ntop(AF_INET, &row->dwAddr, local, 16)) continue;
            if (!strcmp(bind_ip, "0.0.0.0") || !strcmp(bind_ip, local)) {
                found = 1;
                break;
            }
        }
    }
    free(table);
    return found;
}

int lan_peer(const char *bind_ip, const char *peer, char *local)
{
    struct in_addr ip;
    return inet_pton(AF_INET, peer, &ip) == 1 && interface_address(0, bind_ip, ip.s_addr, local);
}

int lan_gateway(char *router, char *local)
{
    MIB_IPFORWARDROW route;
    /* Only consult the local routing table. No packet is sent. */
    if (GetBestRoute(htonl(0x08080808), 0, &route) || !route.dwForwardNextHop) return 0;
    return inet_ntop(AF_INET, &route.dwForwardNextHop, router, 16) &&
           interface_address(route.dwForwardIfIndex, "0.0.0.0", route.dwForwardNextHop, local);
}

void machine_info(Machine *m)
{
    DWORD size = sizeof(m->name);
    MEMORYSTATUSEX memory = {0};
    DISPLAY_DEVICEA display = {0};
    DWORD i;
    GetComputerNameExA(ComputerNameDnsHostname, m->name, &size);
    strcpy(m->os, "Windows");
    strcpy(m->cpu, "Unknown");
    size = sizeof(m->cpu);
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                 "ProcessorNameString", RRF_RT_REG_SZ, NULL, m->cpu, &size);
    strcpy(m->gpu, "Unknown");
    display.cb = sizeof(display);
    for (i = 0; EnumDisplayDevicesA(NULL, i, &display, 0); ++i) {
        if (display.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
            snprintf(m->gpu, sizeof(m->gpu), "%s", display.DeviceString);
            break;
        }
    }
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) m->ram = memory.ullTotalPhys;
}
