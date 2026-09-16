#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "net.h"
#include <orbis/NetCtl.h>

static int info_error, init_error, sleeps, notices, terminations;
static char address[16];
static int net_error;
static int link_state = 3;
int sceNetCtlGetState(int* state) { *state = link_state; return 0; }

int* sceNetErrnoLoc(void) { return &net_error; }
int sceNetCtlInit(void) { return 0; }
void sceNetCtlTerm(void) { terminations++; }
int sceNetInit(void) { return init_error; }
int sceNetTerm(void) { return 0; }
int sceNetPoolCreate(const char* name, int size, int flags) { return 1; }
int sceNetPoolDestroy(int id) { return 0; }
int sceNetCtlGetInfo(int code, OrbisNetCtlInfo* info) {
    memcpy(info->ip_address, address, sizeof(address));
    return info_error;
}
void KernelPrintOut(const char* fmt, ...) {}
void Notify(const char* fmt, ...) { notices++; }
int32_t sceKernelUsleep(uint32_t usec) {
    assert(usec == 1000000);
    /* Simulate an unplugged cable, then DHCP, then a usable LAN address. */
    sleeps++;
    assert(sleeps <= 3);
    if (sleeps == 1) { info_error = 0; strcpy(address, "0.0.0.0"); }
    if (sleeps == 2) strcpy(address, "");
    if (sleeps == 3) strcpy(address, "192.168.1.20");
    return 0;
}

int main(void) {
    char out[16] = "stale";
    assert(net_get_ipv4(out, sizeof(out)) != 0 && !out[0]);
    init_error = -1;
    assert(!net_init() && !net_is_initialized() && terminations == 1);
    init_error = 0;
    assert(net_init());
    assert(net_init());
    assert(net_get_ipv4(NULL, 16) != 0);
    assert(net_get_ipv4(out, 1) != 0);
    const char* invalid[] = { "", "0.0.0.0", "255.255.255.255", "300.1.2.3", "not an address" };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        strcpy(address, invalid[i]);
        strcpy(out, "stale");
        assert(net_get_ipv4(out, sizeof(out)) != 0 && !out[0]);
    }
    memset(address, '1', sizeof(address));
    assert(net_get_ipv4(out, sizeof(out)) != 0 && !out[0]);
    info_error = -1;
    net_wait_ipv4(out, sizeof(out));
    assert(sleeps == 3 && notices == 1 && strcmp(out, "192.168.1.20") == 0);
    net_wait_ipv4(out, sizeof(out));
    assert(sleeps == 3 && notices == 1);
    info_error = -1;
    assert(net_get_ipv4(out, sizeof(out)) != 0 && !out[0]);
    info_error = 0;
    strcpy(address, "10.0.0.12");
    assert(net_get_ipv4(out, sizeof(out)) == 0 && strcmp(out, address) == 0);
    /* A cached IP is not proof that the interface is connected. */
    for (link_state = 0; link_state < 3; ++link_state) {
        strcpy(out, "stale");
        assert(net_get_ipv4(out, sizeof(out)) != 0 && !out[0]);
    }
    assert(net_get_ipv4(out, sizeof(out)) == 0 && strcmp(out, address) == 0);
    net_fini();
    net_fini();
    assert(!net_is_initialized() && terminations == 2);
    puts("network: offline startup, DHCP, reconnect, invalid addresses and cleanup passed");
}
