/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * ucx_io.h contract on whichever backend is built: a server accepts 1..4
 * clients (num-conns), a client connects with retries, the default address
 * is the loopback (DS default addr 127.0.0.1), bytes sent by one end arrive
 * at the other, a server's receive succeeds only when every client sent the
 * same acknowledgement, an interrupt makes a blocked wait return but never
 * cuts a message in half, a closed peer or a missing server is an error, and
 * NULL handles are rejected.
 *
 * A UCX build runs the contract twice: on UCX, then on the host TCP fallback
 * it takes when UCX cannot start (ucp_init fails at the library boundary,
 * ucx_fault.c). UCX that cannot start (config, context or worker) falls back
 * to host TCP, or is an error with MAINSTREAM_UCX_REQUIRE_UCX=1 (ucx_io.c).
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

#ifdef TEST_HAVE_UCX
/* ---- UCX boundary (linked with --wrap): fail the server's accept. ---- */
#include <ucp/api/ucp.h>

#include "ucx_fault.h"
static int g_fake_accept_fails;
ucs_status_t __real_ucp_ep_create(ucp_worker_h worker, const ucp_ep_params_t *params,
                                  ucp_ep_h *ep_p);
ucs_status_t __wrap_ucp_ep_create(ucp_worker_h worker, const ucp_ep_params_t *params,
                                  ucp_ep_h *ep_p);
ucs_status_t __wrap_ucp_ep_create(ucp_worker_h worker, const ucp_ep_params_t *params,
                                  ucp_ep_h *ep_p)
{
    if (g_fake_accept_fails && (params->field_mask & UCP_EP_PARAM_FIELD_CONN_REQUEST))
        return UCS_ERR_NO_MEMORY;
    return __real_ucp_ep_create(worker, params, ep_p);
}

/* GLib boundary of the UCX waits: a timed wait that ends at once, and a clock
 * that jumps g_clock_step forward on every reading. */
static int g_fake_wait_times_out;
static gint64 g_clock_step, g_clock_offset;
gboolean __real_g_cond_wait_until(GCond *cond, GMutex *mutex, gint64 end_time);
gboolean __wrap_g_cond_wait_until(GCond *cond, GMutex *mutex, gint64 end_time);
gboolean __wrap_g_cond_wait_until(GCond *cond, GMutex *mutex, gint64 end_time)
{
    if (g_fake_wait_times_out)
        return FALSE;
    return __real_g_cond_wait_until(cond, mutex, end_time);
}
gint64 __real_g_get_monotonic_time(void);
gint64 __wrap_g_get_monotonic_time(void);
gint64 __wrap_g_get_monotonic_time(void)
{
    g_clock_offset += g_clock_step;
    return __real_g_get_monotonic_time() + g_clock_offset;
}
#endif

/* The backend this pass runs on. */
static gboolean ucx_on(void)
{
#ifdef TEST_HAVE_UCX
    return nvds_ucx_have_ucx() && !ucx_fault.init;
#else
    return nvds_ucx_have_ucx();
#endif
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
    if (ucx_on())
        return; /* these are host-TCP failures; UCX takes another path */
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
        CHECK(strcmp(nvds_ucx_io_backend(server), ucx_on() ? "ucx" : "tcp") == 0,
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
    GError *err = NULL;
    gint64 start;
    char b[4];
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    t = g_thread_new("interrupt", interrupt_later, server);
    start = g_get_monotonic_time();
    CHECK(!nvds_ucx_io_recv(server, b, sizeof(b), &err) && err != NULL,
          "interrupted wait fails with an error");
    g_clear_error(&err);
    CHECK(g_get_monotonic_time() - start < 5 * G_TIME_SPAN_SECOND, "interrupt is prompt");
    g_thread_join(t);
    CHECK(nvds_ucx_io_interrupted(server), "handle reports the interrupt");
    nvds_ucx_io_resume(server);
    CHECK(!nvds_ucx_io_interrupted(server), "resume clears the interrupt");
    nvds_ucx_io_close(server);
}

/* A peer that closes makes the other end's receive fail, on either backend. */
static void test_peer_closed(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    NvDsUcxIO *client;
    GError *err = NULL;
    gint64 start;
    char b[4];
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    client = nvds_ucx_io_connect("127.0.0.1", port, NULL);
    CHECK(client != NULL, "client connects");
    CHECK(nvds_ucx_io_wait_connected(server, 10000, NULL), "server accepts");
    nvds_ucx_io_close(client);
    start = g_get_monotonic_time();
    CHECK(!nvds_ucx_io_recv(server, b, sizeof(b), &err) && err != NULL,
          "receive from a closed peer fails with an error");
    CHECK(g_get_monotonic_time() - start < 10 * G_TIME_SPAN_SECOND,
          "the closed peer is noticed without stopping the receiver");
    g_clear_error(&err);
    nvds_ucx_io_close(server);
}

/* DS: client/server connections are established synchronously, server first.
 * A client with no server fails to connect instead of starting. */
static void test_client_without_server(void)
{
    GError *err = NULL;
    NvDsUcxIO *io = nvds_ucx_io_connect("127.0.0.1", free_port(), &err);
    CHECK(io == NULL && err != NULL, "a client without a server fails to connect");
    g_clear_error(&err);
    nvds_ucx_io_close(io);
}

/* A UCX-only client fails, in bounded time, against a listener that accepts
 * TCP but never answers the UCX handshake. */
static void test_server_never_answers(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    GError *err = NULL;
    NvDsUcxIO *io;
    gint64 start;
    if (!ucx_on() || fd < 0) {
        if (fd >= 0)
            close(fd);
        return; /* the host TCP backend would simply connect to it */
    }
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
              getsockname(fd, (struct sockaddr *)&addr, &len) == 0 && listen(fd, 8) == 0,
          "silent listener");
    g_setenv("MAINSTREAM_UCX_REQUIRE_UCX", "1", TRUE);
    start = g_get_monotonic_time();
    io = nvds_ucx_io_connect("127.0.0.1", ntohs(addr.sin_port), &err);
    CHECK(io == NULL && err != NULL, "no UCX answer: connect fails");
    CHECK(g_get_monotonic_time() - start < 20 * G_TIME_SPAN_SECOND, "connect gives up in time");
    g_unsetenv("MAINSTREAM_UCX_REQUIRE_UCX");
    g_clear_error(&err);
    nvds_ucx_io_close(io);
    close(fd);
}

/* An interrupt at a message boundary ends a connected receive at once. */
static void test_interrupt_at_boundary(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    NvDsUcxIO *client;
    GError *err = NULL;
    GThread *t;
    char b[4];
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    client = nvds_ucx_io_connect("127.0.0.1", port, NULL);
    CHECK(client != NULL && nvds_ucx_io_wait_connected(server, 10000, NULL), "connected");
    t = g_thread_new("interrupt", interrupt_later, server);
    nvds_ucx_io_message_begin(server);
    CHECK(!nvds_ucx_io_recv(server, b, sizeof(b), &err) &&
              g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED),
          "an idle receive at a boundary is interrupted");
    g_clear_error(&err);
    g_thread_join(t);
    nvds_ucx_io_resume(server);
    CHECK(nvds_ucx_io_send(client, "nexttail", 8, NULL) && nvds_ucx_io_recv(server, b, 4, NULL) &&
              memcmp(b, "next", 4) == 0,
          "after resume the next message arrives whole");
    nvds_ucx_io_close(client);
    nvds_ucx_io_close(server); /* with "tail" received but not read */
}

#ifdef TEST_HAVE_UCX
static gpointer connect_main(gpointer data)
{
    return nvds_ucx_io_connect("127.0.0.1", GPOINTER_TO_UINT(data), NULL);
}

/* A client beyond num-conns is rejected; an accept that UCX refuses fails the
 * server's wait with an error and rejects the client. */
static void test_ucx_rejections(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    NvDsUcxIO *first, *extra;
    GError *err = NULL;
    GThread *t;
    g_setenv("MAINSTREAM_UCX_REQUIRE_UCX", "1", TRUE);
    first = nvds_ucx_io_connect("127.0.0.1", port, NULL);
    CHECK(first != NULL, "the first client connects");
    extra = nvds_ucx_io_connect("127.0.0.1", port, &err);
    CHECK(extra == NULL && err != NULL, "a client beyond num-conns is rejected");
    g_clear_error(&err);
    nvds_ucx_io_close(first);
    nvds_ucx_io_close(server);

    port = free_port();
    server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    g_fake_accept_fails = 1;
    t = g_thread_new("client", connect_main, GUINT_TO_POINTER(port));
    CHECK(!nvds_ucx_io_wait_connected(server, 10000, &err) && err != NULL,
          "a refused accept fails the server's wait");
    g_clear_error(&err);
    extra = g_thread_join(t);
    CHECK(extra == NULL, "the refused client does not connect");
    g_fake_accept_fails = 0;
    nvds_ucx_io_close(extra);
    nvds_ucx_io_close(server);
    g_unsetenv("MAINSTREAM_UCX_REQUIRE_UCX");
}

/* UCX that cannot start (config, context or worker) is an error when UCX is
 * required, and otherwise falls back to the host TCP backend. */
static void test_ucx_cannot_start(void)
{
    static const char *what[] = {"ucp_config_read", "ucp_init", "ucp_worker_create"};
    for (guint i = 0; i < G_N_ELEMENTS(what); i++) {
        int *flag = i == 0 ? &ucx_fault.config_read : i == 1 ? &ucx_fault.init : &ucx_fault.worker;
        guint16 port = free_port();
        GError *err = NULL;
        NvDsUcxIO *server, *client;
        char msg[96];
        *flag = 1;
        g_setenv("MAINSTREAM_UCX_REQUIRE_UCX", "1", TRUE);
        server = nvds_ucx_io_listen("127.0.0.1", port, 1, &err);
        snprintf(msg, sizeof msg, "%s fails: a required-UCX server fails with an error", what[i]);
        CHECK(server == NULL && err != NULL, msg);
        g_clear_error(&err);
        client = nvds_ucx_io_connect("127.0.0.1", port, &err);
        snprintf(msg, sizeof msg, "%s fails: a required-UCX client fails with an error", what[i]);
        CHECK(client == NULL && err != NULL, msg);
        g_clear_error(&err);
        g_unsetenv("MAINSTREAM_UCX_REQUIRE_UCX");
        server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
        client = nvds_ucx_io_connect("127.0.0.1", port, NULL);
        snprintf(msg, sizeof msg, "%s fails: both ends fall back to host TCP", what[i]);
        CHECK(server && client && strcmp(nvds_ucx_io_backend(server), "tcp") == 0 &&
                  strcmp(nvds_ucx_io_backend(client), "tcp") == 0 &&
                  nvds_ucx_io_wait_connected(server, 10000, NULL),
              msg);
        nvds_ucx_io_close(client);
        nvds_ucx_io_close(server);
        *flag = 0;
    }
}

/* A server whose clients do not arrive in time fails its wait with an error. */
static void test_ucx_accept_timeout(void)
{
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", free_port(), 1, NULL);
    GError *err = NULL;
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    g_fake_wait_times_out = 1;
    CHECK(!nvds_ucx_io_wait_connected(server, 10000, &err) && err != NULL &&
              strstr(err->message, "timeout") != NULL,
          "no client in time: the wait fails with a timeout error");
    g_fake_wait_times_out = 0;
    g_clear_error(&err);
    nvds_ucx_io_close(server);
}

/* Closing an endpoint waits a bounded time for its outstanding sends: one
 * that never completes is cancelled and the close returns. */
static void test_ucx_close_gives_up(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    NvDsUcxIO *client = nvds_ucx_io_connect("127.0.0.1", port, NULL);
    gint64 start;
    CHECK(server && client && nvds_ucx_io_wait_connected(server, 10000, NULL), "connected");
    CHECK(nvds_ucx_io_send(client, "data", 4, NULL), "client sends");
    ucx_fault.stuck = 1;
    g_clock_step = 31 * G_TIME_SPAN_SECOND;
    start = __real_g_get_monotonic_time();
    nvds_ucx_io_close(client);
    ucx_fault.stuck = 0;
    g_clock_step = 0;
    CHECK(__real_g_get_monotonic_time() - start < 5 * G_TIME_SPAN_SECOND,
          "a close that never completes returns once its time is up");
    nvds_ucx_io_close(server);
}
#endif

typedef struct {
    guint16 port;
    guint stall_ms; /* pause between the two halves of the first message */
} Sender;

/* Sends message 1 ("AAAA" then, after a pause, "BBBB") and message 2 ("CCCC"). */
static gpointer sender_main(gpointer data)
{
    Sender *s = data;
    NvDsUcxIO *io = nvds_ucx_io_connect("127.0.0.1", s->port, NULL);
    char done[1];
    if (!io)
        return NULL;
    nvds_ucx_io_message_begin(io);
    if (nvds_ucx_io_send(io, "AAAA", 4, NULL)) {
        g_usleep(s->stall_ms * 1000);
        if (nvds_ucx_io_send(io, "BBBB", 4, NULL)) {
            nvds_ucx_io_message_begin(io);
            if (nvds_ucx_io_send(io, "CCCC", 4, NULL))
                (void)nvds_ucx_io_recv(io, done, 1, NULL);
        }
    }
    nvds_ucx_io_close(io);
    return NULL;
}

/* An interrupt (a flush) that arrives inside a message lets the message
 * finish, so the receive after resume starts at the next message. */
static void test_interrupt_waits_for_message_boundary(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    Sender s = {.port = port, .stall_ms = 400};
    GThread *t, *intr;
    char b[5] = {0};
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    t = g_thread_new("sender", sender_main, &s);
    CHECK(nvds_ucx_io_wait_connected(server, 10000, NULL), "server accepts");
    nvds_ucx_io_message_begin(server);
    CHECK(nvds_ucx_io_recv(server, b, 4, NULL) && memcmp(b, "AAAA", 4) == 0,
          "first half of message 1");
    intr = g_thread_new("interrupt", interrupt_later, server);
    CHECK(nvds_ucx_io_recv(server, b, 4, NULL) && memcmp(b, "BBBB", 4) == 0,
          "an interrupt inside a message lets the message finish");
    g_thread_join(intr);
    nvds_ucx_io_resume(server);
    nvds_ucx_io_message_begin(server);
    memset(b, 0, sizeof(b));
    CHECK(nvds_ucx_io_recv(server, b, 4, NULL) && memcmp(b, "CCCC", 4) == 0,
          "after resume the stream is in step with the sender");
    nvds_ucx_io_send(server, "x", 1, NULL);
    g_thread_join(t);
    nvds_ucx_io_close(server);
}

/* A message the peer leaves unfinished past the grace period fails; later
 * transfers fail too instead of reading the middle of a message. */
static void test_unfinished_message_fails(void)
{
    guint16 port = free_port();
    NvDsUcxIO *server = nvds_ucx_io_listen("127.0.0.1", port, 1, NULL);
    Sender s = {.port = port, .stall_ms = 6000};
    GThread *t, *intr;
    GError *err = NULL;
    gint64 start;
    char b[4];
    CHECK(server != NULL, "server listens");
    if (!server)
        return;
    t = g_thread_new("sender", sender_main, &s);
    CHECK(nvds_ucx_io_wait_connected(server, 10000, NULL), "server accepts");
    nvds_ucx_io_message_begin(server);
    CHECK(nvds_ucx_io_recv(server, b, 4, NULL), "first half of message 1");
    intr = g_thread_new("interrupt", interrupt_later, server);
    start = g_get_monotonic_time();
    CHECK(!nvds_ucx_io_recv(server, b, 4, NULL), "a stalled message fails after the interrupt");
    CHECK(g_get_monotonic_time() - start < 5 * G_TIME_SPAN_SECOND, "within the grace period");
    g_thread_join(intr);
    nvds_ucx_io_resume(server);
    nvds_ucx_io_message_begin(server);
    CHECK(!nvds_ucx_io_recv(server, b, 4, &err) && err != NULL,
          "the cut stream fails later transfers with an error");
    g_clear_error(&err);
    CHECK(!nvds_ucx_io_send(server, "x", 1, NULL), "sends fail on the cut stream too");
    nvds_ucx_io_close(server);
    g_thread_join(t);
}

static void run_contract(void)
{
    test_num_conns_range();
    test_socket_failures();
    test_default_addresses();
    test_disagreeing_clients();
    test_interrupt();
    test_peer_closed();
    test_client_without_server();
    test_server_never_answers();
    test_interrupt_at_boundary();
    test_interrupt_waits_for_message_boundary();
    test_unfinished_message_fails();
}

int main(void)
{
    g_setenv("UCX_TLS", "tcp,sm,self", FALSE);
    test_null_handles();
    run_contract();
#ifdef TEST_HAVE_UCX
    test_ucx_rejections();
    test_ucx_cannot_start();
    test_ucx_accept_timeout();
    test_ucx_close_gives_up();
    /* The same contract on the host TCP fallback of this UCX build. */
    ucx_fault.init = 1;
    run_contract();
    ucx_fault.init = 0;
#endif
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsucx_io: all checks passed (%s backend)\n", nvds_ucx_have_ucx() ? "ucx" : "tcp");
    return 0;
}
