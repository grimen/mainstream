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
    /* A UCX endpoint failed (peer closed or unreachable); sticky. */
    gboolean failed;
    /* An interrupt ended a transfer inside a message; sticky. */
    gboolean cut;
    /* Bytes of the current message moved so far (streaming thread only). */
    gsize msg_bytes;
    gint64 interrupt_at;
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
    /* Received data UCX still holds per endpoint (ucp_stream_recv_data_nb). */
    struct {
        guint8 *data;
        size_t len, off;
    } rx[4];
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
    io->addr = g_strdup(addr ? addr : "127.0.0.1");
    io->port = port;
    return io;
}

/* How long an interrupted transfer may take to finish its message. */
#define MESSAGE_GRACE (2 * G_TIME_SPAN_SECOND)

static void io_fail(NvDsUcxIO *io, GError **err, const char *msg)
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

/* TRUE when a blocked transfer must give up now. Closing and a failed peer
 * end it at once. An interrupt ends it at once only at a message boundary;
 * inside a message it may finish within MESSAGE_GRACE, after which the stream
 * is marked cut (the peer and this end are no longer in step). */
static gboolean must_abort(NvDsUcxIO *io)
{
    gint64 since;
    if (g_atomic_int_get(&io->stop) || g_atomic_int_get(&io->failed))
        return TRUE;
    if (!g_cancellable_is_cancelled(io->cancel))
        return FALSE;
    if (io->msg_bytes == 0)
        return TRUE;
    g_mutex_lock(&io->mu);
    since = g_get_monotonic_time() - io->interrupt_at;
    g_mutex_unlock(&io->mu);
    if (since < MESSAGE_GRACE)
        return FALSE;
    io->cut = TRUE;
    return TRUE;
}

static void abort_error(NvDsUcxIO *io, GError **err)
{
    if (io->cut)
        io_fail(io, err, "stream out of step: an interrupt cut a message");
    else if (g_atomic_int_get(&io->failed))
        io_fail(io, err, "UCX peer closed or unreachable");
    else if (err && !*err)
        g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_CANCELLED, "interrupted");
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
    } while (s == UCS_INPROGRESS && !must_abort(io));
    /* Only sends wait here; UCX cannot cancel one, it releases it when done. */
    ucp_request_free(req);
    return s;
}

static void on_ep_err(void *arg, ucp_ep_h ep, ucs_status_t status);

/* Accept in the connection handler, so a client's connect completes (DS:
 * connections are established synchronously) whether or not the server is
 * already blocked in nvds_ucx_io_wait_connected. Clients beyond num-conns are
 * rejected. */
static void on_conn(ucp_conn_request_h req, void *arg)
{
    NvDsUcxIO *io = arg;
    g_mutex_lock(&io->mu);
    if (io->n_connected < io->num_conns) {
        ucp_ep_h *slot = io->n_connected == 0 ? &io->ep : &io->extra_ep[io->n_connected - 1];
        ucp_ep_params_t ep;
        memset(&ep, 0, sizeof(ep));
        ep.field_mask = UCP_EP_PARAM_FIELD_CONN_REQUEST | UCP_EP_PARAM_FIELD_ERR_HANDLER |
                        UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE;
        ep.conn_request = req;
        ep.err_mode = UCP_ERR_HANDLING_MODE_PEER;
        ep.err_handler.cb = on_ep_err;
        ep.err_handler.arg = io;
        if (ucp_ep_create(io->worker, &ep, slot) == UCS_OK)
            io->n_connected++;
        else {
            ucp_listener_reject(io->listener, req);
            if (!io->err)
                io->err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED,
                                              "ucp_ep_create (accept) failed");
        }
    }
    else
        ucp_listener_reject(io->listener, req);
    g_cond_broadcast(&io->cv);
    g_mutex_unlock(&io->mu);
}

/* With UCP_ERR_HANDLING_MODE_PEER, UCX reports a peer that closed or could
 * not be reached here; blocked transfers see io->failed and end. */
static void on_ep_err(void *arg, ucp_ep_h ep, ucs_status_t status)
{
    NvDsUcxIO *io = arg;
    (void)ep;
    (void)status;
    g_mutex_lock(&io->mu);
    g_atomic_int_set(&io->failed, TRUE);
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
    gint64 end = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    gboolean ok;
    const char *why = "UCX accept cancelled";
    g_mutex_lock(&io->mu);
    while (io->n_connected < io->num_conns && !io->err && !g_atomic_int_get(&io->stop) &&
           !g_cancellable_is_cancelled(io->cancel)) {
        if (!g_cond_wait_until(&io->cv, &io->mu, end)) {
            why = "UCX accept timeout";
            break;
        }
    }
    ok = io->n_connected >= io->num_conns && !io->err;
    if (io->err)
        why = io->err->message;
    if (!ok && err && !*err)
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", why);
    g_mutex_unlock(&io->mu);
    if (ok)
        g_atomic_int_set(&io->connected, TRUE);
    return ok;
}

/* Close one endpoint, waiting at most 30 s for its outstanding sends. A force
 * close (a failed or never-answered endpoint) drops them instead. */
static void ucx_ep_close(NvDsUcxIO *io, ucp_ep_h ep, gboolean force)
{
    ucp_request_param_t p;
    ucs_status_ptr_t req;
    memset(&p, 0, sizeof(p));
    if (force) {
        p.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS;
        p.flags = UCP_EP_CLOSE_FLAG_FORCE;
    }
    req = ucp_ep_close_nbx(ep, &p);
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
}

/* Client-server endpoint creation returns before the server answers. A flush
 * completes once the connection is up; a refused or unreachable server fails
 * the endpoint instead (DS: these connections are established synchronously).
 * On failure the endpoint is closed before the flush request is released:
 * UCX must not find a released request pending when the endpoint goes. */
static gboolean ucx_established(NvDsUcxIO *io, gint64 deadline)
{
    ucp_request_param_t p;
    ucs_status_ptr_t req;
    ucs_status_t s = UCS_OK;
    gboolean ok;
    memset(&p, 0, sizeof(p));
    req = ucp_ep_flush_nbx(io->ep, &p);
    s = UCS_PTR_IS_ERR(req) ? UCS_PTR_STATUS(req) : UCS_OK;
    req = UCS_PTR_IS_ERR(req) ? NULL : req;
    while (req && (s = ucp_request_check_status(req)) == UCS_INPROGRESS &&
           g_get_monotonic_time() < deadline)
        ucp_worker_progress(io->worker);
    ok = s == UCS_OK && !g_atomic_int_get(&io->failed);
    /* A force close completes a flush still pending on the endpoint. */
    if (!ok) {
        ucx_ep_close(io, io->ep, TRUE);
        io->ep = NULL;
    }
    if (req)
        ucp_request_free(req);
    return ok;
}

static gboolean ucx_connect(NvDsUcxIO *io, GError **err)
{
    struct sockaddr_in sa;
    ucp_ep_params_t ep;
    ucs_status_t st;
    /* Retry for about as long as the TCP fallback does (80 x 50 ms). */
    gint64 deadline = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
    if (!ucx_ctx_worker(io, err))
        return FALSE;
    if (!fill_sa(&sa, io->addr, io->port)) {
        io_fail(io, err, "bad connect addr");
        return FALSE;
    }
    while (g_get_monotonic_time() < deadline) {
        memset(&ep, 0, sizeof(ep));
        ep.field_mask = UCP_EP_PARAM_FIELD_FLAGS | UCP_EP_PARAM_FIELD_SOCK_ADDR |
                        UCP_EP_PARAM_FIELD_ERR_HANDLER | UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE;
        ep.flags = UCP_EP_PARAMS_FLAGS_CLIENT_SERVER;
        ep.err_mode = UCP_ERR_HANDLING_MODE_PEER;
        ep.sockaddr.addr = (struct sockaddr *)&sa;
        ep.sockaddr.addrlen = sizeof(sa);
        ep.err_handler.cb = on_ep_err;
        ep.err_handler.arg = io;
        st = ucp_ep_create(io->worker, &ep, &io->ep);
        if (st == UCS_OK && ucx_established(io, deadline)) {
            io->n_connected = 1;
            g_atomic_int_set(&io->connected, TRUE);
            return TRUE;
        }
        g_atomic_int_set(&io->failed, FALSE);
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
    /* A posted send cannot be taken back: its bytes count as moved. */
    io->msg_bytes += n;
    if (wait_req(io, req) != UCS_OK) {
        abort_error(io, err);
        io_fail(io, err, "ucp_stream_send failed");
        return FALSE;
    }
    return TRUE;
}

/* Takes data UCX has already received instead of posting a receive request:
 * a posted stream receive cannot be cancelled, and one left behind by an
 * interrupt would swallow the next message. Every byte taken counts toward
 * the current message. */
static gboolean ucx_recv_one(NvDsUcxIO *io, guint idx, void *buf, gsize n, GError **err)
{
    ucp_ep_h ep = idx == 0 ? io->ep : io->extra_ep[idx - 1];
    guint8 *out = buf;
    gsize got = 0;
    while (got < n) {
        gsize take;
        if (!io->rx[idx].data) {
            size_t len = 0;
            /* NULL: nothing received yet. It fails only without UCP_FEATURE_STREAM,
             * which ucx_ctx_worker always requests. */
            void *d = ucp_stream_recv_data_nb(ep, &len);
            if (!d) {
                if (must_abort(io)) {
                    abort_error(io, err);
                    io_fail(io, err, "ucp_stream_recv failed");
                    return FALSE;
                }
                ucp_worker_progress(io->worker);
                continue;
            }
            io->rx[idx].data = d;
            io->rx[idx].len = len;
            io->rx[idx].off = 0;
        }
        take = MIN(n - got, io->rx[idx].len - io->rx[idx].off);
        memcpy(out + got, io->rx[idx].data + io->rx[idx].off, take);
        io->rx[idx].off += take;
        got += take;
        io->msg_bytes += take;
        if (io->rx[idx].off == io->rx[idx].len) {
            ucp_stream_data_release(ep, io->rx[idx].data);
            io->rx[idx].data = NULL;
        }
    }
    return TRUE;
}

static void ucx_close(NvDsUcxIO *io)
{
    /* No connection may be accepted while the endpoints are closed. */
    if (io->listener) {
        ucp_listener_destroy(io->listener);
        io->listener = NULL;
    }
    /* A force-close can discard the EOS marker after the local send
     * completes, leaving the peer's GstPushSrc blocked forever. Drain the
     * stream before stopping the progress thread. */
    for (guint i = 0; i < io->num_conns; i++) {
        ucp_ep_h *slot = i == 0 ? &io->ep : &io->extra_ep[i - 1];
        if (!*slot)
            continue;
        if (io->rx[i].data)
            ucp_stream_data_release(*slot, io->rx[i].data);
        ucx_ep_close(io, *slot, g_atomic_int_get(&io->failed));
        *slot = NULL;
    }
    g_atomic_int_set(&io->stop, TRUE);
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

/* Waits for cond in short slices so an interrupt is honoured only at a message
 * boundary (see must_abort). Once a TCP socket polls readable (writable), a
 * non-blocking receive (send) returns data or EOF (moves bytes) or fails. */
static gboolean tcp_wait(NvDsUcxIO *io, GSocket *s, GIOCondition cond, GError **err)
{
    for (;;) {
        if (must_abort(io)) {
            abort_error(io, err);
            return FALSE;
        }
        if (g_socket_condition_timed_wait(s, cond, 50 * 1000, io->msg_bytes ? NULL : io->cancel,
                                          NULL))
            return TRUE;
    }
}

static gboolean tcp_send_all(NvDsUcxIO *io, GSocket *s, const void *buf, gsize n, GError **err)
{
    const guint8 *p = buf;
    while (n) {
        GError *e = NULL;
        gssize w;
        if (!tcp_wait(io, s, G_IO_OUT, err))
            return FALSE;
        w = g_socket_send_with_blocking(s, (const gchar *)p, n, FALSE, NULL, &e);
        if (w <= 0) {
            g_propagate_error(err, e);
            return FALSE;
        }
        p += w;
        n -= (gsize)w;
        io->msg_bytes += (gsize)w;
    }
    return TRUE;
}

static gboolean tcp_recv_all(NvDsUcxIO *io, GSocket *s, void *buf, gsize n, GError **err)
{
    guint8 *p = buf;
    while (n) {
        GError *e = NULL;
        gssize r;
        if (!tcp_wait(io, s, G_IO_IN, err))
            return FALSE;
        r = g_socket_receive_with_blocking(s, (gchar *)p, n, FALSE, NULL, &e);
        if (r == 0)
            g_set_error_literal(&e, G_IO_ERROR, G_IO_ERROR_CONNECTION_CLOSED, "peer closed");
        if (r <= 0) {
            g_propagate_error(err, e);
            return FALSE;
        }
        p += r;
        n -= (gsize)r;
        io->msg_bytes += (gsize)r;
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
    if (io->cut) {
        abort_error(io, err);
        return FALSE;
    }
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
    if (io->cut) {
        abort_error(io, err);
        return FALSE;
    }
    if (!g_atomic_int_get(&io->connected) && !nvds_ucx_io_wait_connected(io, 10000, err))
        return FALSE;
#ifdef MAINSTREAM_HAVE_UCX
    if (io->use_ucx) {
        for (guint i = 0; i < io->n_connected; i++) {
            void *target = i == 0 ? buf : g_malloc(n);
            gboolean ok =
                ucx_recv_one(io, i, target, n, err) && (i == 0 || memcmp(target, buf, n) == 0);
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
    g_mutex_lock(&io->mu);
    io->interrupt_at = g_get_monotonic_time();
    g_mutex_unlock(&io->mu);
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

void nvds_ucx_io_message_begin(NvDsUcxIO *io)
{
    if (io)
        io->msg_bytes = 0;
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
