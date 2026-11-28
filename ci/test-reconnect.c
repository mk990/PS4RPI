/* Exercise the real accept loop with a cached address and listener failures. */
#include "../RPI/server.c"

void console_share_update(bool connected, bool address_changed) {}
void console_share_poll(void) {}

static unsigned ticks, reopen_calls, suspend_calls, polls;
static bool saw_offline, saw_new_ip;
void KernelPrintOut(const char* fmt, ...) {}
void Notify(const char* fmt, ...) {}
const char* sb_error_str(int error) { return "test listener failure"; }
void tv_network(const char* ip, int port) {
    if (!*ip) saw_offline = true;
    if (!strcmp(ip, "192.168.1.102")) saw_new_ip = true;
}
int net_get_ipv4(char* ip, size_t size) {
    if (ticks < 200) snprintf(ip, size, "192.168.1.101");
    else if (ticks < 400) { *ip = '\0'; return -1; }
    else if (ticks < 600) snprintf(ip, size, "192.168.1.101");
    else snprintf(ip, size, "192.168.1.102");
    return 0;
}
void sb_suspend_listener(sb_Server* srv) { suspend_calls++; srv->sockfd = -1; }
int sb_reopen_listener(sb_Server* srv, const char* host, const char* port) {
    assert(!strcmp(port, "12800"));
    reopen_calls++;
    if (reopen_calls == 1) return SB_EFAILURE;
    srv->sockfd = 10;
    return SB_RES_OK;
}
int sb_poll_server(sb_Server* srv) {
    assert(srv->sockfd == 10);
    polls++;
    return polls == 400 ? SB_EBADSTATE : SB_RES_OK;
}
int32_t sceKernelUsleep(uint32_t usec) {
    assert(usec == SERVER_POLL_INTERVAL_US);
    if (++ticks == 1000) s_server_started = false;
    return 0;
}
int main(void) {
    sb_Server server = { .sockfd = 10 };
    s_server = &server;
    s_server_started = true;
    s_port = 12800;
    strcpy(s_ip_address, "192.168.1.101");
    assert(server_listen());
    assert(saw_offline && saw_new_ip && suspend_calls >= 2 && reopen_calls >= 4);
    assert(polls > 400 && server.sockfd == 10);
    puts("reconnect: offline, same IP, new IP, failed rebind and dead listener recovery passed");
}
