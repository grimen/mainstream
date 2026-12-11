/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * ucx_io.h contract on whichever backend is built: a server accepts 1..4
 * clients (num-conns), a client connects with retries, the default address
 * is the loopback (DS default addr 127.0.0.1), bytes sent by one end arrive
 * at the other, a server's receive succeeds only when every client sent the
 * same acknowledgement, an interrupt makes a blocked wait return, and NULL
 * handles are rejected.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ucx_io.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- GIO boundary (linked with --wrap): fail socket creation or listen(2). ---- */
#include <gio/gio.h>
static int g_fake_socket_new_fails;
static int g_fake_listen_fails;
GSocket *__real_g_socket_new(GSocketFamily family, GSocketType type, GSocketProtocol protocol,
                             GError **error);
GSocket *__wrap_g_socket_new(GSocketFamily family, GSocketType type, GSocketProtocol protocol,
                             GError **error);
GSocket *__wrap_g_socket_new(GSocketFamily family, GSocketType type, GSocketProtocol protocol,
                             GError **error)
{
    if (g_fake_socket_new_fails) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_OPEN_FILES, "no sockets");
        return NULL;
    }
    return __real_g_socket_new(family, type, protocol, error);
}
gboolean __real_g_socket_listen(GSocket *socket, GError **error);
gboolean __wrap_g_socket_listen(GSocket *socket, GError **error);
gboolean __wrap_g_socket_listen(GSocket *socket, GError **error)
{
    if (g_fake_listen_fails) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "listen refused");
        return FALSE;
    }
    return __real_g_socket_listen(socket, error);
}

static guint16 free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    guint16 port = 0;
    if (fd < 0)
        return 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static void test_null_handles(void)
{
    char b[1] = {0};
    CHECK(strcmp(nvds_ucx_io_backend(NULL), "none") == 0, "no backend without a handle");
    CHECK(!nvds_ucx_io_send(NULL, b, 1, NULL), "send needs a handle");
    CHECK(!nvds_ucx_io_recv(NULL, b, 1, NULL), "recv needs a handle");
    CHECK(!nvds_ucx_io_wait_connected(NULL, 0, NULL), "wait needs a handle");
    CHECK(!nvds_ucx_io_interrupted(NULL), "no handle is not interrupted");
    nvds_ucx_io_interrupt(NULL);
    nvds_ucx_io_resume(NULL);
    nvds_ucx_io_close(NULL);
}

static void test_num_conns_range(void)
{
    GError *err = NULL;
    NvDsUcxIO *io = nvds_ucx_io_listen("127.0.0.1", free_port(), 0, &err);
    CHECK(io == NULL && err != NULL, "num-conns 0 is rejected with an error");
    g_clear_error(&err);
    io = nvds_ucx_io_listen("127.0.0.1", free_port(), 5, &err);
    CHECK(io == NULL && err != NULL, "num-conns 5 is rejected with an error");
    g_clear_error(&err);
}

/* The host TCP backend reports a socket it cannot create or a listen that fails. */
static void test_socket_failures(void)
{
    GError *err = NULL;
    NvDsUcxIO *io;
    if (nvds_ucx_have_ucx())
        return; /* these are host-TCP failures; UCX builds take another path */
    g_fake_socket_new_fails = 1;
    io = nvds_ucx_io_listen("127.0.0.1", free_port(), 1, &err);
    CHECK(io == NULL && err != NULL, "listen without a socket fails with an error");
    g_clear_error(&err);
    io = nvds_ucx_io_connect("127.0.0.1", free_port(), &err);
    CHECK(io == NULL && err != NULL, "connect without a socket fails with an error");
    g_clear_error(&err);
    g_fake_socket_new_fails = 0;
    g_fake_listen_fails = 1;
    io = nvds_ucx_io_listen("127.0.0.1", free_port(), 1, &err);
    CHECK(io == NULL && err != NULL, "a refused listen fails with an error");
    g_clear_error(&err);
    g_fake_listen_fails = 0;
}

typedef struct {
    guint16 port;
    const char *addr;
    const char *ack;
    gboolean ok;
} Client;

static gpointer client_main(gpointer data)
{
    Client *c = data;
    NvDsUcxIO *io = nvds_ucx_io_connect(c->addr, c->port, NULL);
    char got[6] = {0};
    if (!io)
        return NULL;
    c->ok = nvds_ucx_io_wait_connected(io, 0, NULL) &&
            nvds_ucx_io_recv(io, got, sizeof(got), NULL) && memcmp(got, "hello", 6) == 0 &&
            nvds_ucx_io_send(io, c->ack, 4, NULL) && nvds_ucx_io_recv(io, got, 1, NULL);
    nvds_ucx_io_close(io);
    return NULL;
}

/* Default (NULL) and wildcard addresses: the server is reachable at the
 * loopback, data flows both ways, and the server waits for its client. */
static void test_default_addresses(void)
{
    static const char *listen_addrs[] = {NULL, "0.0.0.0"};
    for (guint i = 0; i < G_N_ELEMENTS(listen_addrs); i++) {
        guint16 port = free_port();
        NvDsUcxIO *server = nvds_ucx_io_listen(listen_addrs[i], port, 1, NULL);
        Client c = {.port = port, .addr = NULL, .ack = "ACK"};
        char ack[4] = {0};
        GThread *t;
        CHECK(server != NULL, "server listens");
        if (!server)
            continue;
        CHECK(strcmp(nvds_ucx_io_backend(server), nvds_ucx_have_ucx() ? "ucx" : "tcp") == 0,
              "server backend matches the build");
        t = g_thread_new("client", client_main, &c);
        CHECK(nvds_ucx_io_wait_connected(server, 10000, NULL), "server accepts its client");
        CHECK(nvds_ucx_io_send(server, "hello", 6, NULL), "server sends");
        CHECK(nvds_ucx_io_recv(server, ack, 4, NULL) && strcmp(ack, "ACK") == 0,
              "server receives the acknowledgement");
        CHECK(nvds_ucx_io_send(server, "x", 1, NULL), "server releases the client");
        g_thread_join(t);
        CHECK(c.ok, "client exchanged data with the default-address server");
        CHECK(!nvds_ucx_io_send(server, NULL, 1, NULL), "send rejects a NULL buffer");
        CHECK(!nvds_ucx_io_recv(server, NULL, 1, NULL), "recv rejects a NULL buffer");
        nvds_ucx_io_close(server);
    }
}

/* num-conns=2: acknowledgements that differ between clients fail the receive. */
static void test_disagreeing_clients(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 2, NULL);
    Client c[2] = {{.port = port, .addr = "127.0.0.1", .ack = "AAA"},
                   {.port = port, .addr = "127.0.0.1", .ack = "BBB"}};
    GThread *t[2];
    GError *err = NULL;
    char ack[4] = {0};
    CHECK(server != NULL, "server listens for two clients");
    if (!server)
        return;
    for (guint i = 0; i < 2; i++)
        t[i] = g_thread_new("client", client_main, &c[i]);
    CHECK(nvds_ucx_io_send(server, "hello", 6, NULL), "broadcast reaches both clients");
    CHECK(!nvds_ucx_io_recv(server, ack, 4, &err) && err != NULL,
          "different acknowledgements fail with an error");
    g_clear_error(&err);
    nvds_ucx_io_send(server, "x", 1, NULL);
    for (guint i = 0; i < 2; i++)
        g_thread_join(t[i]);
    nvds_ucx_io_close(server);
}

static gpointer interrupt_later(gpointer data)
{
    g_usleep(200 * 1000);
    nvds_ucx_io_interrupt(data);
    return NULL;
}

/* An interrupt ends a server's wait for a client; resume clears it. */
static void test_interrupt(void)
{
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", free_port(), 1, NULL);
    GThread *t;
    gint64 start;
    char b[4];
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    t = g_thread_new("interrupt", interrupt_later, server);
    start = g_get_monotonic_time();
    CHECK(!nvds_ucx_io_recv(server, b, sizeof(b), NULL), "interrupted wait fails");
    CHECK(g_get_monotonic_time() - start < 5 * G_TIME_SPAN_SECOND, "interrupt is prompt");
    g_thread_join(t);
    CHECK(nvds_ucx_io_interrupted(server), "handle reports the interrupt");
    nvds_ucx_io_resume(server);
    CHECK(!nvds_ucx_io_interrupted(server), "resume clears the interrupt");
    nvds_ucx_io_close(server);
}

/* A peer that closes makes the other end's receive fail. */
static void test_peer_closed(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    NvDsUcxIO *client;
    char b[4];
    if (nvds_ucx_have_ucx()) {
        /* Known gap: a UCX stream receive does not observe a closed peer. */
        puts("nvdsucx_io: peer-close detection not asserted on the UCX backend");
        nvds_ucx_io_close(server);
        return;
    }
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    client = nvds_ucx_io_connect("127.0.0.1", port, NULL);
    CHECK(client != NULL, "client connects");
    CHECK(nvds_ucx_io_wait_connected(server, 10000, NULL), "server accepts");
    nvds_ucx_io_close(client);
    CHECK(!nvds_ucx_io_recv(server, b, sizeof(b), NULL), "receive from a closed peer fails");
    nvds_ucx_io_close(server);
}

int main(void)
{
    g_setenv("UCX_TLS", "tcp,sm,self", FALSE);
    test_null_handles();
    test_num_conns_range();
    test_socket_failures();
    test_default_addresses();
    test_disagreeing_clients();
    test_interrupt();
    test_peer_closed();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsucx_io: all checks passed (%s backend)\n", nvds_ucx_have_ucx() ? "ucx" : "tcp");
    return 0;
}
