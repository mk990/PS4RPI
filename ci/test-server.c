/* Run the actual server implementation on host sockets under ASan/UBSan. */
#include <assert.h>
#include <stdatomic.h>
#include <sys/stat.h>
static int file_stat(int fd, struct stat* info);
#define fstat file_stat
#include "../RPI/sandbird.c"
#undef fstat

/* The bundled PS4 SDK reads st_blocks (8) where it expects st_size. */
static int file_stat(int fd, struct stat* info) {
    int result = fstat(fd, info);
    if (result == 0) info->st_size = 8;
    return result;
}

static atomic_int requests, closed, handler_entered;
static int fail_socket;
static const char* file_path;

void KernelPrintOut(const char* fmt, ...) {}
int sceNetSocket(const char* name, int family, int type, int protocol) {
    return fail_socket ? -42 : socket(family, type, protocol);
}
int sceNetBind(int fd, const OrbisNetSockaddr* address, OrbisNetSocklen_t len) {
    return bind(fd, (const struct sockaddr*)address, len);
}
int sceNetSetsockopt(int fd, int level, int option, const void* value, OrbisNetSocklen_t len) {
    return setsockopt(fd, level, option, value, len);
}

static void pause_ms(unsigned int ms) {
    struct timespec delay = { ms / 1000, (ms % 1000) * 1000000 };
    nanosleep(&delay, NULL);
}

static int handler(sb_Event* event) {
    if (event->type == SB_EV_CLOSE) atomic_fetch_add(&closed, 1);
    if (event->type != SB_EV_REQUEST) return SB_RES_OK;
    atomic_fetch_add(&requests, 1);
    if (strcmp(event->path, "/slow") == 0) {
        atomic_store(&handler_entered, 1);
        pause_ms(150);
    }
    if (strcmp(event->path, "/file") == 0) {
        int send_buffer = 16384;
        assert(setsockopt(event->stream->sockfd, SOL_SOCKET, SO_SNDBUF,
                          &send_buffer, sizeof(send_buffer)) == 0);
        return sb_send_file(event->stream, file_path);
    }
    return sb_writef(event->stream, "ok %zu %llu", (size_t)123, 9876543210ULL);
}

static sb_Server* make_server(void) {
    /* Reserve an ephemeral port, then reopen it through the production API. */
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t length = sizeof(address);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0 && bind(fd, (struct sockaddr*)&address, length) == 0);
    assert(getsockname(fd, (struct sockaddr*)&address, &length) == 0);
    close(fd);
    char port[16];
    snprintf(port, sizeof(port), "%u", ntohs(address.sin_port));
    sb_Options opts = { .handler = handler, .host = "127.0.0.1", .port = port,
        .timeout = "100", .max_lifetime = "1000", .max_request_size = "32768" };
    sb_Server* server = sb_new_server(&opts);
    assert(server);
    return server;
}

static int connect_client(sb_Server* server) {
    struct sockaddr_in address;
    socklen_t length = sizeof(address);
    assert(getsockname(server->sockfd, (struct sockaddr*)&address, &length) == 0);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval timeout = { .tv_sec = 3 };
    assert(fd >= 0);
    assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    assert(connect(fd, (struct sockaddr*)&address, length) == 0);
    return fd;
}

static size_t active(sb_Server* server) {
    pthread_mutex_lock(&server->stream_mtx);
    size_t n = server->active_streams;
    pthread_mutex_unlock(&server->stream_mtx);
    return n;
}

static void drain(sb_Server* server) {
    for (int i = 0; i < 300 && active(server); i++) pause_ms(10);
    assert(active(server) == 0);
}

static void request(sb_Server* server, const char* message, int expected) {
    int before = atomic_load(&requests);
    int fd = connect_client(server);
    assert(send(fd, message, strlen(message), MSG_NOSIGNAL) == (ssize_t)strlen(message));
    assert(sb_poll_server(server) == SB_RES_OK);
    char response[256];
    ssize_t n = recv(fd, response, sizeof(response) - 1, 0);
    if (expected) {
        assert(n > 0);
        response[n] = '\0';
        assert(strstr(response, "HTTP/1.1 200 OK"));
    } else {
        assert(n == 0 || (n < 0 && errno == ECONNRESET));
    }
    close(fd);
    drain(server);
    assert(atomic_load(&requests) == before + expected);
}

static void request_file(sb_Server* server, size_t size) {
    char path[] = "/tmp/ps4rpi-static.XXXXXX";
    int file = mkstemp(path);
    assert(file >= 0);
    unsigned char* expected = malloc(size ? size : 1);
    assert(expected);
    for (size_t i = 0; i < size; ++i) expected[i] = (unsigned char)i;
    assert(write(file, expected, size) == (ssize_t)size);
    close(file);
    file_path = path;
    int fd = connect_client(server);
    const char* message = "GET /file HTTP/1.1\r\n\r\n";
    assert(send(fd, message, strlen(message), MSG_NOSIGNAL) > 0);
    assert(sb_poll_server(server) == SB_RES_OK);
    char* response = calloc(size + 4096, 1);
    assert(response);
    if (size > 32768) pause_ms(25);
    size_t received = 0;
    for (;;) {
        ssize_t n = recv(fd, response + received, size + 4095 - received, 0);
        assert(n >= 0);
        if (!n) break;
        received += n;
        assert(received < size + 4095);
    }
    char length_header[64];
    snprintf(length_header, sizeof(length_header), "Content-Length: %zu\r\n", size);
    assert(strstr(response, length_header));
    char* body = strstr(response, "\r\n\r\n");
    assert(body);
    body += 4;
    assert(received - (size_t)(body - response) == size);
    assert(memcmp(body, expected, size) == 0);
    free(response);
    free(expected);
    close(fd);
    drain(server);
    unlink(path);
    file_path = NULL;
}

int main(void) {
    alarm(30);
    sb_close_server(NULL);
    assert(!sb_new_server(NULL));
    sb_Options invalid = { .handler = handler, .port = "bad" };
    assert(!sb_new_server(&invalid));
    invalid.port = "12800x";
    assert(!sb_new_server(&invalid));
    invalid.port = "12800";
    fail_socket = 1;
    assert(!sb_new_server(&invalid));
    fail_socket = 0;
    sb_Server* server = make_server();
    struct sockaddr_in address;
    socklen_t length = sizeof(address);
    assert(getsockname(server->sockfd, (struct sockaddr*)&address, &length) == 0);
    char port[16];
    snprintf(port, sizeof(port), "%u", ntohs(address.sin_port));
    invalid.host = "127.0.0.1";
    invalid.port = port;
    assert(!sb_new_server(&invalid)); /* Bind failure must be safe to clean up. */

    /* Reopen the same port after losing a listener, including a failed retry. */
    sb_suspend_listener(server);
    assert(server->sockfd == -1);
    fail_socket = 1;
    assert(sb_reopen_listener(server, "127.0.0.1", port) != SB_RES_OK);
    assert(server->sockfd == -1);
    fail_socket = 0;
    assert(sb_reopen_listener(server, "127.0.0.1", port) == SB_RES_OK);
    request(server, "GET / HTTP/1.1\r\n\r\n", 1);
    assert(sb_reopen_listener(server, "127.0.0.1", port) == SB_RES_OK);
    request(server, "GET / HTTP/1.1\r\n\r\n", 1);

    /* Rebinding must leave a request already owned by a worker intact. */
    int pending = connect_client(server);
    const char* partial = "GET / HTTP/1.1\r\nX-Pending: ";
    assert(send(pending, partial, strlen(partial), MSG_NOSIGNAL) > 0);
    assert(sb_poll_server(server) == SB_RES_OK);
    assert(active(server) == 1);
    assert(sb_reopen_listener(server, "127.0.0.1", port) == SB_RES_OK);
    assert(send(pending, "yes\r\n\r\n", 7, MSG_NOSIGNAL) == 7);
    char pending_response[256];
    ssize_t received = recv(pending, pending_response, sizeof(pending_response) - 1, 0);
    assert(received > 0);
    pending_response[received] = '\0';
    assert(strstr(pending_response, "HTTP/1.1 200 OK"));
    close(pending);
    drain(server);

    request_file(server, 331); /* Manifest, with a bogus 8-byte stat size. */
    request_file(server, 20000); /* Icon spanning multiple read buffers. */
    request_file(server, 4 * 1024 * 1024); /* Package larger than the socket buffers. */
    request_file(server, 0);

    request(server, "GET / HTTP/1.1\r\n\r\n", 1);
    request(server, "POST / HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}", 1);
    request(server, "POST / HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 1);
    request(server, "POST / HTTP/1.1\r\nContent-Length: 999999999999999999999\r\n\r\n", 0);
    request(server, "POST / HTTP/1.1\r\nContent-Length: -1\r\n\r\n", 0);
    request(server, "POST / HTTP/1.1\r\nContent-Length: 32768\r\n\r\n", 0);
    request(server, "POST / HTTP/1.1\r\nContent-Length: 12junk\r\n\r\n", 0);
    request(server, "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", 0);
    request(server, "GET /%00 HTTP/1.1\r\n\r\n", 0);
    request(server, "GET /%zz HTTP/1.1\r\n\r\n", 0);
    request(server, "GET / H\r\n\r\n", 0);
    request(server, "GET / HTTP/1.1\rbroken\r\n\r\n", 1); /* Parser must not spin. */
    char oversized[17000];
    memset(oversized, 'x', sizeof(oversized));
    memcpy(oversized, "GET / HTTP/1.1\r\nX: ", 19);
    oversized[sizeof(oversized) - 1] = '\0';
    request(server, oversized, 0);

    int idle = connect_client(server);
    assert(sb_poll_server(server) == SB_RES_OK);
    char byte;
    assert(recv(idle, &byte, 1, 0) == 0); /* Idle socket times out. */
    close(idle);
    drain(server);
    for (int i = 0; i < 150; i++) request(server, "GET / HTTP/1.1\r\n\r\n", 1);

    /* Close during a live callback and idle receive: workers own their buffers. */
    int slow = connect_client(server);
    const char* message = "GET /slow HTTP/1.1\r\n\r\n";
    assert(send(slow, message, strlen(message), MSG_NOSIGNAL) > 0);
    assert(sb_poll_server(server) == SB_RES_OK);
    for (int i = 0; i < 100 && !atomic_load(&handler_entered); i++) pause_ms(1);
    assert(atomic_load(&handler_entered));
    idle = connect_client(server);
    assert(sb_poll_server(server) == SB_RES_OK);
    sb_close_server(server);
    close(slow);
    close(idle);

    server = make_server();
    /* A write to a shut-down socket deterministically raises SIGPIPE. */
    int canceled[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, canceled) == 0);
    sb_Stream* broken = sb_stream_new(server, canceled[0]);
    assert(broken);
    const char* get = "GET / HTTP/1.1\r\n\r\n";
    assert(write(canceled[1], get, strlen(get)) == (ssize_t)strlen(get));
    assert(shutdown(canceled[0], SHUT_WR) == 0);
    sb_stream_link(broken);
    pthread_t worker;
    assert(pthread_create(&worker, NULL, conn_thread, broken) == 0);
    assert(pthread_join(worker, NULL) == 0 && active(server) == 0);
    close(canceled[1]);
    request(server, get, 1);

    int clients[MAX_CONNECTIONS + 1];
    for (size_t i = 0; i < sizeof(clients) / sizeof(*clients); i++) clients[i] = connect_client(server);
    assert(sb_poll_server(server) == SB_RES_OK && active(server) <= MAX_CONNECTIONS);
    sb_close_server(server);
    for (size_t i = 0; i < sizeof(clients) / sizeof(*clients); i++) close(clients[i]);

    /* A failed file read used to turn -1 into a huge unsigned send length. */
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    sb_Stream stream = { .sockfd = pair[0], .send_fd = open("/", O_RDONLY), .send_remaining = 1 };
    assert(stream.send_fd >= 0);
    assert(sb_stream_send(&stream) == SB_EFAILURE && stream.send_buf.len == 0);
    close(stream.send_fd);
    close(pair[0]); close(pair[1]);
    sb_buffer_deinit(&stream.send_buf);

    sb_Buffer formatted = {0};
    assert(sb_buffer_writef(&formatted, "%0800d %zu %llu", 1, (size_t)123, 9876543210ULL) == 0);
    assert(formatted.len == 815 && strstr(formatted.s, "123 9876543210"));
    sb_buffer_deinit(&formatted);
    puts("server: failed startup, malformed requests, timeouts, repeated requests, limits and active shutdown passed");
}
