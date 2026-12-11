/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * OSS UCX wrap (pkg-config ucx) with host TCP fallback when UCX is absent.
 * Does not require InfiniBand; UCX_TLS defaults to tcp,sm,self if unset.
 */
#include "ucx_io.h"

#include <gio/gio.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_UCX
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <ucp/api/ucp.h>
#endif

struct NvDsUcxIO {
    gboolean is_server;
    gboolean use_ucx;
    gboolean connected;
    gboolean stop;
    guint num_conns;
    guint n_connected;
    gchar *addr;
    guint port;
    GMutex mu;
    GCond cv;
    GError *err;
    GThread *progress;
    /* Cancelled by element unlock so blocked waits return during shutdown. */
    GCancellable *cancel;
#ifdef MAINSTREAM_HAVE_UCX
    ucp_context_h ctx;
    ucp_worker_h worker;
    ucp_listener_h listener;
    ucp_ep_h ep;
    ucp_ep_h extra_ep[3];
    GQueue requests;
#endif
    GSocket *listen_sock;
    GSocket *sock;
    GSocket *extra_sock[3];
};

gboolean nvds_ucx_have_ucx(void)
{
#ifdef MAINSTREAM_HAVE_UCX
    return TRUE;
#else
    return FALSE;
#endif
}

const char *nvds_ucx_io_backend(NvDsUcxIO *io)
{
    if (!io)
        return "none";
    return io->use_ucx ? "ucx" : "tcp";
}

static NvDsUcxIO *io_new(gboolean server, const char *addr, guint port)
{
    NvDsUcxIO *io = g_new0(NvDsUcxIO, 1);
    g_mutex_init(&io->mu);
    g_cond_init(&io->cv);
    io->cancel = g_cancellable_new();
    io->is_server = server;
    io->num_conns = 1;
#ifdef MAINSTREAM_HAVE_UCX
    g_queue_init(&io->requests);
#endif
    io->addr = g_strdup(addr ? addr : "127.0.0.1");
    io->port = port;
    return io;
}

G_GNUC_UNUSED static void io_fail(NvDsUcxIO *io, GError **err, const char *msg)
{
    if (err && !*err)
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", msg);
    if (io) {
        g_mutex_lock(&io->mu);
        if (!io->err)
            io->err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, msg);
        g_cond_broadcast(&io->cv);
        g_mutex_unlock(&io->mu);
    }
}

#ifdef MAINSTREAM_HAVE_UCX
static gpointer ucx_progress(gpointer data)
{
    NvDsUcxIO *io = data;
    while (!g_atomic_int_get(&io->stop)) {
        ucp_worker_progress(io->worker);
        g_usleep(200);
    }
    return NULL;
}

static ucs_status_t wait_req(NvDsUcxIO *io, ucs_status_ptr_t req)
{
    ucs_status_t s;
    if (req == NULL)
        return UCS_OK;
    if (UCS_PTR_IS_ERR(req))
        return UCS_PTR_STATUS(req);
    do {
        ucp_worker_progress(io->worker);
        s = ucp_request_check_status(req);
    } while (s == UCS_INPROGRESS && !g_atomic_int_get(&io->stop) &&
             !g_cancellable_is_cancelled(io->cancel));
    if (s == UCS_INPROGRESS)
        ucp_request_cancel(io->worker, req);
    ucp_request_free(req);
    return s;
}

static void on_conn(ucp_conn_request_h req, void *arg)
{
    NvDsUcxIO *io = arg;
    g_mutex_lock(&io->mu);
    if (io->n_connected + g_queue_get_length(&io->requests) < io->num_conns)
        g_queue_push_tail(&io->requests, req);
    else
        ucp_listener_reject(io->listener, req);
    g_cond_broadcast(&io->cv);
    g_mutex_unlock(&io->mu);
}

static void on_ep_err(void *arg, ucp_ep_h ep, ucs_status_t status)
{
    NvDsUcxIO *io = arg;
    (void)ep;
    (void)status;
    g_mutex_lock(&io->mu);
    g_atomic_int_set(&io->connected, FALSE);
    g_cond_broadcast(&io->cv);
    g_mutex_unlock(&io->mu);
}

static gboolean ucx_ctx_worker(NvDsUcxIO *io, GError **err)
{
    ucp_params_t params;
    ucp_worker_params_t wp;
    ucp_config_t *cfg = NULL;
    ucs_status_t st;
    const char *tls = g_getenv("UCX_TLS");

    if (!tls)
        tls = "tcp,sm,self";

    st = ucp_config_read(NULL, NULL, &cfg);
    if (st != UCS_OK) {
        io_fail(io, err, "ucp_config_read failed");
        return FALSE;
    }
    (void)ucp_config_modify(cfg, "TLS", tls);

    memset(&params, 0, sizeof(params));
    params.field_mask = UCP_PARAM_FIELD_FEATURES;
    params.features = UCP_FEATURE_STREAM | UCP_FEATURE_WAKEUP;
    st = ucp_init(&params, cfg, &io->ctx);
    ucp_config_release(cfg);
    if (st != UCS_OK) {
        io_fail(io, err, "ucp_init failed");
        return FALSE;
    }
    memset(&wp, 0, sizeof(wp));
    wp.field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE;
    wp.thread_mode = UCS_THREAD_MODE_MULTI;
    st = ucp_worker_create(io->ctx, &wp, &io->worker);
    if (st != UCS_OK) {
        ucp_cleanup(io->ctx);
        io->ctx = NULL;
        io_fail(io, err, "ucp_worker_create failed");
        return FALSE;
    }
    io->progress = g_thread_new("nvdsucx-progress", ucx_progress, io);
    io->use_ucx = TRUE;
    return TRUE;
}

static gboolean fill_sa(struct sockaddr_in *sa, const char *addr, guint port)
{
    memset(sa, 0, sizeof(*sa));
    sa->sin_family = AF_INET;
    sa->sin_port = htons((guint16)port);
    if (!addr || addr[0] == '\0' || g_strcmp0(addr, "0.0.0.0") == 0)
        sa->sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, addr, &sa->sin_addr) != 1)
        return FALSE;
    return TRUE;
}

static gboolean ucx_listen(NvDsUcxIO *io, GError **err)
{
    struct sockaddr_in sa;
    ucp_listener_params_t lp;
    ucs_status_t st;
    if (!ucx_ctx_worker(io, err))
        return FALSE;
    if (!fill_sa(&sa, io->addr, io->port)) {
        io_fail(io, err, "bad listen addr");
        return FALSE;
    }
    memset(&lp, 0, sizeof(lp));
    lp.field_mask = UCP_LISTENER_PARAM_FIELD_SOCK_ADDR | UCP_LISTENER_PARAM_FIELD_CONN_HANDLER;
    lp.sockaddr.addr = (struct sockaddr *)&sa;
    lp.sockaddr.addrlen = sizeof(sa);
    lp.conn_handler.cb = on_conn;
    lp.conn_handler.arg = io;
    st = ucp_listener_create(io->worker, &lp, &io->listener);
    if (st != UCS_OK) {
        io_fail(io, err, "ucp_listener_create failed");
        return FALSE;
    }
    return TRUE;
}

static gboolean ucx_accept(NvDsUcxIO *io, GError **err)
{
    ucp_ep_params_t ep;
    ucs_status_t st;
    gint64 end = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    while (io->n_connected < io->num_conns) {
        ucp_conn_request_h request;
        ucp_ep_h *slot = io->n_connected == 0 ? &io->ep : &io->extra_ep[io->n_connected - 1];
        g_mutex_lock(&io->mu);
        while (g_queue_is_empty(&io->requests) && !g_atomic_int_get(&io->stop) &&
               !g_cancellable_is_cancelled(io->cancel)) {
            if (!g_cond_wait_until(&io->cv, &io->mu, end)) {
                g_mutex_unlock(&io->mu);
                io_fail(io, err, "UCX accept timeout");
                return FALSE;
            }
        }
        request = g_queue_pop_head(&io->requests);
        g_mutex_unlock(&io->mu);
        if (!request) {
            io_fail(io, err, "UCX accept cancelled");
            return FALSE;
        }
        memset(&ep, 0, sizeof(ep));
        ep.field_mask = UCP_EP_PARAM_FIELD_CONN_REQUEST | UCP_EP_PARAM_FIELD_ERR_HANDLER;
        ep.conn_request = request;
        ep.err_handler.cb = on_ep_err;
        ep.err_handler.arg = io;
        st = ucp_ep_create(io->worker, &ep, slot);
        if (st != UCS_OK) {
            io_fail(io, err, "ucp_ep_create (accept) failed");
            return FALSE;
        }
        g_mutex_lock(&io->mu);
        io->n_connected++;
        g_mutex_unlock(&io->mu);
    }
    g_atomic_int_set(&io->connected, TRUE);
    return TRUE;
}

static gboolean ucx_connect(NvDsUcxIO *io, GError **err)
{
    struct sockaddr_in sa;
    ucp_ep_params_t ep;
    ucs_status_t st;
    int tries;
    if (!ucx_ctx_worker(io, err))
        return FALSE;
    if (!fill_sa(&sa, io->addr, io->port)) {
        io_fail(io, err, "bad connect addr");
        return FALSE;
    }
    for (tries = 0; tries < 80; tries++) {
        memset(&ep, 0, sizeof(ep));
        ep.field_mask = UCP_EP_PARAM_FIELD_FLAGS | UCP_EP_PARAM_FIELD_SOCK_ADDR |
                        UCP_EP_PARAM_FIELD_ERR_HANDLER;
        ep.flags = UCP_EP_PARAMS_FLAGS_CLIENT_SERVER;
        ep.sockaddr.addr = (struct sockaddr *)&sa;
        ep.sockaddr.addrlen = sizeof(sa);
        ep.err_handler.cb = on_ep_err;
        ep.err_handler.arg = io;
        st = ucp_ep_create(io->worker, &ep, &io->ep);
        if (st == UCS_OK) {
            io->n_connected = 1;
            g_atomic_int_set(&io->connected, TRUE);
            return TRUE;
        }
        g_usleep(50000);
    }
    io_fail(io, err, "ucp_ep_create (client) failed");
    return FALSE;
}

static gboolean ucx_send_one(NvDsUcxIO *io, ucp_ep_h endpoint, const void *buf, gsize n,
                             GError **err)
{
    ucp_request_param_t p;
    ucs_status_ptr_t req;
    memset(&p, 0, sizeof(p));
    req = ucp_stream_send_nbx(endpoint, buf, n, &p);
    if (wait_req(io, req) != UCS_OK) {
        io_fail(io, err, "ucp_stream_send failed");
        return FALSE;
    }
    return TRUE;
}

static gboolean ucx_recv_one(NvDsUcxIO *io, ucp_ep_h endpoint, void *buf, gsize n, GError **err)
{
    ucp_request_param_t p;
    ucs_status_ptr_t req;
    size_t recvd = 0;
    memset(&p, 0, sizeof(p));
    p.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS;
    p.flags = UCP_STREAM_RECV_FLAG_WAITALL;
    req = ucp_stream_recv_nbx(endpoint, buf, n, &recvd, &p);
    if (wait_req(io, req) != UCS_OK) {
        io_fail(io, err, "ucp_stream_recv failed");
        return FALSE;
    }
    return TRUE;
}

static void ucx_close(NvDsUcxIO *io)
{
    ucp_request_param_t p;
    ucs_status_ptr_t req;
    /* A force-close can discard the EOS marker after the local send
     * completes, leaving the peer's GstPushSrc blocked forever. Drain the
     * stream before stopping the progress thread. */
    for (guint i = 0; i < io->num_conns; i++) {
        ucp_ep_h *slot = i == 0 ? &io->ep : &io->extra_ep[i - 1];
        if (!*slot)
            continue;
        memset(&p, 0, sizeof(p));
        req = ucp_ep_close_nbx(*slot, &p);
        if (req && !UCS_PTR_IS_ERR(req)) {
            gint64 deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
            ucs_status_t status;
            do {
                ucp_worker_progress(io->worker);
                status = ucp_request_check_status(req);
            } while (status == UCS_INPROGRESS && g_get_monotonic_time() < deadline);
            if (status == UCS_INPROGRESS)
                ucp_request_cancel(io->worker, req);
            ucp_request_free(req);
        }
        *slot = NULL;
    }
    g_atomic_int_set(&io->stop, TRUE);
    if (io->listener) {
        g_mutex_lock(&io->mu);
        while (!g_queue_is_empty(&io->requests))
            ucp_listener_reject(io->listener, g_queue_pop_head(&io->requests));
        g_mutex_unlock(&io->mu);
        ucp_listener_destroy(io->listener);
        io->listener = NULL;
    }
    if (io->progress) {
        g_thread_join(io->progress);
        io->progress = NULL;
    }
    if (io->worker) {
        ucp_worker_destroy(io->worker);
        io->worker = NULL;
    }
    if (io->ctx) {
        ucp_cleanup(io->ctx);
        io->ctx = NULL;
    }
}
#endif

/* addr is an IPv4 address; anything else is an error, not the loopback. */
static GSocketAddress *make_addr(const char *addr, guint port, GError **err)
{
    GInetAddress *ia;
    GSocketAddress *sa;
    ia = g_inet_address_new_from_string(addr ? addr : "127.0.0.1");
    if (!ia || g_inet_address_get_family(ia) != G_SOCKET_FAMILY_IPV4) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                    "addr '%s' is not an IPv4 address", addr);
        if (ia)
            g_object_unref(ia);
        return NULL;
    }
    sa = g_inet_socket_address_new(ia, (guint16)port);
    g_object_unref(ia);
    return sa;
}

static gboolean tcp_send_all(NvDsUcxIO *io, GSocket *s, const void *buf, gsize n, GError **err)
{
    const guint8 *p = buf;
    while (n) {
        gssize w = g_socket_send(s, (const gchar *)p, n, io->cancel, err);
        if (w <= 0)
            return FALSE;
        p += w;
        n -= (gsize)w;
    }
    return TRUE;
}

static gboolean tcp_recv_all(NvDsUcxIO *io, GSocket *s, void *buf, gsize n, GError **err)
{
    guint8 *p = buf;
    while (n) {
        gssize r = g_socket_receive(s, (gchar *)p, n, io->cancel, err);
        if (r <= 0)
            return FALSE;
        p += r;
        n -= (gsize)r;
    }
    return TRUE;
}

static gboolean tcp_listen(NvDsUcxIO *io, GError **err)
{
    GSocketAddress *sa;
    GError *e = NULL;
    io->listen_sock =
        g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, &e);
    if (!io->listen_sock) {
        g_propagate_error(err, e);
        return FALSE;
    }
    g_socket_set_blocking(io->listen_sock, TRUE);
    sa = make_addr(io->addr, io->port, err);
    if (!sa)
        return FALSE;
    if (!g_socket_bind(io->listen_sock, sa, TRUE, &e)) {
        g_object_unref(sa);
        g_propagate_error(err, e);
        return FALSE;
    }
    g_object_unref(sa);
    if (!g_socket_listen(io->listen_sock, &e)) {
        g_propagate_error(err, e);
        return FALSE;
    }
    io->use_ucx = FALSE;
    return TRUE;
}

static gboolean tcp_accept(NvDsUcxIO *io, GError **err)
{
    GError *e = NULL;
    for (guint i = 0; i < io->num_conns; i++) {
        GSocket **slot = i == 0 ? &io->sock : &io->extra_sock[i - 1];
        *slot = g_socket_accept(io->listen_sock, io->cancel, &e);
        if (!*slot) {
            g_propagate_error(err, e);
            return FALSE;
        }
        io->n_connected++;
    }
    g_atomic_int_set(&io->connected, TRUE);
    return TRUE;
}

static gboolean tcp_connect(NvDsUcxIO *io, GError **err)
{
    GSocketAddress *sa;
    GError *e = NULL;
    int tries;
    io->sock = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, &e);
    if (!io->sock) {
        g_propagate_error(err, e);
        return FALSE;
    }
    sa = make_addr(io->addr, io->port, err);
    if (!sa)
        return FALSE;
    for (tries = 0; tries < 80; tries++) {
        g_clear_error(&e);
        if (g_socket_connect(io->sock, sa, NULL, &e)) {
            g_object_unref(sa);
            io->use_ucx = FALSE;
            io->n_connected = 1;
            g_atomic_int_set(&io->connected, TRUE);
            return TRUE;
        }
        g_usleep(50000);
    }
    g_object_unref(sa);
    g_propagate_error(err, e);
    return FALSE;
}

NvDsUcxIO *nvds_ucx_io_listen(const char *addr, guint port, guint num_conns, GError **err)
{
    NvDsUcxIO *io = io_new(TRUE, addr, port);
    if (num_conns < 1 || num_conns > 4) {
        io_fail(io, err, "num-conns must be in 1..4");
        nvds_ucx_io_close(io);
        return NULL;
    }
    io->num_conns = num_conns;
#ifdef MAINSTREAM_HAVE_UCX
    if (ucx_listen(io, err))
        return io;
    if (g_strcmp0(g_getenv("MAINSTREAM_UCX_REQUIRE_UCX"), "1") == 0) {
        nvds_ucx_io_close(io);
        return NULL;
    }
    g_clear_error(err);
    nvds_ucx_io_close(io);
    io = io_new(TRUE, addr, port);
    io->num_conns = num_conns;
#else
    if (g_strcmp0(g_getenv("MAINSTREAM_UCX_REQUIRE_UCX"), "1") == 0) {
        io_fail(io, err, "UCX required but not built");
        nvds_ucx_io_close(io);
        return NULL;
    }
#endif
    if (!tcp_listen(io, err)) {
        nvds_ucx_io_close(io);
        return NULL;
    }
    return io;
}

NvDsUcxIO *nvds_ucx_io_connect(const char *addr, guint port, GError **err)
{
    NvDsUcxIO *io = io_new(FALSE, addr, port);
#ifdef MAINSTREAM_HAVE_UCX
    if (ucx_connect(io, err))
        return io;
    if (g_strcmp0(g_getenv("MAINSTREAM_UCX_REQUIRE_UCX"), "1") == 0) {
        nvds_ucx_io_close(io);
        return NULL;
    }
    g_clear_error(err);
    nvds_ucx_io_close(io);
    io = io_new(FALSE, addr, port);
#else
    if (g_strcmp0(g_getenv("MAINSTREAM_UCX_REQUIRE_UCX"), "1") == 0) {
        io_fail(io, err, "UCX required but not built");
        nvds_ucx_io_close(io);
        return NULL;
    }
#endif
    if (!tcp_connect(io, err)) {
        nvds_ucx_io_close(io);
        return NULL;
    }
    return io;
}

gboolean nvds_ucx_io_wait_connected(NvDsUcxIO *io, gint timeout_ms, GError **err)
{
    (void)timeout_ms;
    if (!io)
        return FALSE;
    if (g_atomic_int_get(&io->connected))
        return TRUE;
#ifdef MAINSTREAM_HAVE_UCX
    if (io->use_ucx)
        return io->is_server && ucx_accept(io, err);
#endif
    /* A TCP client is connected from creation on, so only a server waits here. */
    return io->is_server && tcp_accept(io, err);
}

gboolean nvds_ucx_io_send(NvDsUcxIO *io, const void *buf, gsize n, GError **err)
{
    if (!io || !buf)
        return FALSE;
    if (!g_atomic_int_get(&io->connected) && !nvds_ucx_io_wait_connected(io, 10000, err))
        return FALSE;
#ifdef MAINSTREAM_HAVE_UCX
    if (io->use_ucx) {
        for (guint i = 0; i < io->n_connected; i++) {
            ucp_ep_h ep = i == 0 ? io->ep : io->extra_ep[i - 1];
            if (!ucx_send_one(io, ep, buf, n, err))
                return FALSE;
        }
        return TRUE;
    }
#endif
    for (guint i = 0; i < io->n_connected; i++) {
        GSocket *sock = i == 0 ? io->sock : io->extra_sock[i - 1];
        if (!tcp_send_all(io, sock, buf, n, err))
            return FALSE;
    }
    return TRUE;
}

gboolean nvds_ucx_io_recv(NvDsUcxIO *io, void *buf, gsize n, GError **err)
{
    if (!io || !buf)
        return FALSE;
    if (!g_atomic_int_get(&io->connected) && !nvds_ucx_io_wait_connected(io, 10000, err))
        return FALSE;
#ifdef MAINSTREAM_HAVE_UCX
    if (io->use_ucx) {
        for (guint i = 0; i < io->n_connected; i++) {
            ucp_ep_h ep = i == 0 ? io->ep : io->extra_ep[i - 1];
            void *target = i == 0 ? buf : g_malloc(n);
            gboolean ok =
                ucx_recv_one(io, ep, target, n, err) && (i == 0 || memcmp(target, buf, n) == 0);
            if (i != 0)
                g_free(target);
            if (!ok) {
                io_fail(io, err, "UCX clients returned different acknowledgements");
                return FALSE;
            }
        }
        return TRUE;
    }
#endif
    for (guint i = 0; i < io->n_connected; i++) {
        GSocket *sock = i == 0 ? io->sock : io->extra_sock[i - 1];
        void *target = i == 0 ? buf : g_malloc(n);
        gboolean ok =
            tcp_recv_all(io, sock, target, n, err) && (i == 0 || memcmp(target, buf, n) == 0);
        if (i != 0)
            g_free(target);
        if (!ok) {
            io_fail(io, err, "TCP clients returned different acknowledgements");
            return FALSE;
        }
    }
    return TRUE;
}

void nvds_ucx_io_interrupt(NvDsUcxIO *io)
{
    if (!io)
        return;
    g_cancellable_cancel(io->cancel);
    g_mutex_lock(&io->mu);
    g_cond_broadcast(&io->cv);
    g_mutex_unlock(&io->mu);
}

void nvds_ucx_io_resume(NvDsUcxIO *io)
{
    if (io)
        g_cancellable_reset(io->cancel);
}

gboolean nvds_ucx_io_interrupted(NvDsUcxIO *io)
{
    return io && g_cancellable_is_cancelled(io->cancel);
}

void nvds_ucx_io_close(NvDsUcxIO *io)
{
    if (!io)
        return;
    g_atomic_int_set(&io->stop, TRUE);
    g_mutex_lock(&io->mu);
    g_cond_broadcast(&io->cv);
    g_mutex_unlock(&io->mu);
#ifdef MAINSTREAM_HAVE_UCX
    if (io->use_ucx)
        ucx_close(io);
#endif
    if (io->sock) {
        g_socket_close(io->sock, NULL);
        g_object_unref(io->sock);
        io->sock = NULL;
    }
    for (guint i = 0; i < G_N_ELEMENTS(io->extra_sock); i++) {
        if (io->extra_sock[i]) {
            g_socket_close(io->extra_sock[i], NULL);
            g_object_unref(io->extra_sock[i]);
            io->extra_sock[i] = NULL;
        }
    }
    if (io->listen_sock) {
        g_socket_close(io->listen_sock, NULL);
        g_object_unref(io->listen_sock);
        io->listen_sock = NULL;
    }
    g_clear_error(&io->err);
    g_clear_object(&io->cancel);
    g_free(io->addr);
    g_mutex_clear(&io->mu);
    g_cond_clear(&io->cv);
    g_free(io);
}
