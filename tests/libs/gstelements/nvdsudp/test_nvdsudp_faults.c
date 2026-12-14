/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsudpsrc / nvdsudpsink
 * and internal udp_gio fallback elements:
 * plugin module registration, register failure, invalid property IDs,
 * parse_udp_uri NULL location, inner_bound_port socket fallback, build/add/ghost
 * failure cascades, re-entrant build, udp_gio parse_inet fallback, multicast join,
 * g_socket_new / buffer alloc / map / receive error paths.
 */
#include "gstnvdsudp.h"
#include "udp_gio.h"

#include <dlfcn.h>
#include <gio/gio.h>
#include <gst/base/gstbasesink.h>
#include <gst/base/gstbasesrc.h>
#include <gst/base/gstpushsrc.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_reg = 0;
static int g_fail_socket_new = 0;
static int g_fail_buf_alloc = 0;
static int g_fail_buf_map = 0;
static int g_fail_recv = 0;
static int g_fail_bin_add = 0;
static int g_make_mode = 0; /* 1=NULL for udpsrc/udpsink, 2=return gio_sink for udpsrc */
static int g_fail_uri_loc = 0;
static int g_fail_ghost_target = 0;

gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_reg && name && strcmp(name, "nvdsudpsrc") == 0) {
        g_fail_reg = 0;
        return FALSE;
    }
    return __real_gst_element_register(plugin, name, rank, type);
}

GSocket *__real_g_socket_new(GSocketFamily family, GSocketType type, GSocketProtocol protocol,
                             GError **error);
GSocket *__wrap_g_socket_new(GSocketFamily family, GSocketType type, GSocketProtocol protocol,
                             GError **error)
{
    if (g_fail_socket_new) {
        g_fail_socket_new = 0;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "injected socket_new failure");
        return NULL;
    }
    return __real_g_socket_new(family, type, protocol, error);
}

GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                          GstAllocationParams *params);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                          GstAllocationParams *params)
{
    if (g_fail_buf_alloc) {
        g_fail_buf_alloc = 0;
        return NULL;
    }
    return __real_gst_buffer_new_allocate(allocator, size, params);
}

gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map) {
        g_fail_buf_map = 0;
        return FALSE;
    }
    return __real_gst_buffer_map(buffer, info, flags);
}

gssize __real_g_socket_receive(GSocket *socket, gchar *buffer, gsize size,
                               GCancellable *cancellable, GError **error);
gssize __wrap_g_socket_receive(GSocket *socket, gchar *buffer, gsize size,
                               GCancellable *cancellable, GError **error)
{
    if (g_fail_recv) {
        g_fail_recv = 0;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "injected recv error");
        return -1;
    }
    return __real_g_socket_receive(socket, buffer, size, cancellable, error);
}

gboolean __real_gst_bin_add(GstBin *bin, GstElement *element);
gboolean __wrap_gst_bin_add(GstBin *bin, GstElement *element)
{
    if (g_fail_bin_add) {
        g_fail_bin_add = 0;
        return FALSE;
    }
    return __real_gst_bin_add(bin, element);
}

static GType sock_only_elem_get_type(void);

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_make_mode == 1 && factoryname &&
        (strcmp(factoryname, "udpsrc") == 0 || strcmp(factoryname, "udpsink") == 0))
        return NULL;
    if (g_make_mode == 2 && factoryname && strcmp(factoryname, "udpsrc") == 0)
        return g_object_new(sock_only_elem_get_type(), "name", name, NULL);
    return __real_gst_element_factory_make(factoryname, name);
}

gchar *__real_gst_uri_get_location(const gchar *uri);
gchar *__wrap_gst_uri_get_location(const gchar *uri)
{
    if (g_fail_uri_loc) {
        g_fail_uri_loc = 0;
        return NULL;
    }
    return __real_gst_uri_get_location(uri);
}

gboolean __real_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget);
gboolean __wrap_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget)
{
    if (g_fail_ghost_target && newtarget != NULL) {
        g_fail_ghost_target = 0;
        return FALSE;
    }
    return __real_gst_ghost_pad_set_target(gpad, newtarget);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsudp_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        _exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvdsudp_register succeeded in child");
}

static void poke_invalid_prop(GObject *obj)
{
    GObjectClass *oc = G_OBJECT_GET_CLASS(obj);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(obj, 9999, &gv, ps);
    oc->get_property(obj, 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);
}

static void test_gio_elements(void)
{
    GstElement *gsrc = gst_nv_dsudp_gio_src_new();
    GstElement *gsink = gst_nv_dsudp_gio_sink_new();
    CHECK(gsrc && gsink, "created gio src & sink");

    poke_invalid_prop(G_OBJECT(gsrc));
    poke_invalid_prop(G_OBJECT(gsink));

    GstBaseSrcClass *bsrc_c = GST_BASE_SRC_GET_CLASS(gsrc);
    GstPushSrcClass *psrc_c = GST_PUSH_SRC_GET_CLASS(gsrc);
    GstBaseSinkClass *bsink_c = GST_BASE_SINK_GET_CLASS(gsink);

    /* create() before start -> !self->socket (182). */
    GstBuffer *out = NULL;
    CHECK(psrc_c->create(GST_PUSH_SRC(gsrc), &out) == GST_FLOW_ERROR, "gio src create pre-start");

    /* render() before start -> !self->socket || !self->dest (484). */
    GstBuffer *inbuf = gst_buffer_new_allocate(NULL, 8, NULL);
    CHECK(bsink_c->render(GST_BASE_SINK(gsink), inbuf) == GST_FLOW_ERROR,
          "gio sink render pre-start");

    /* g_socket_new failure on both src (104-106) and sink (454-456). */
    g_fail_socket_new = 1;
    CHECK(bsrc_c->start(GST_BASE_SRC(gsrc)) == FALSE, "gio src start socket_new fail");
    g_fail_socket_new = 1;
    CHECK(bsink_c->start(GST_BASE_SINK(gsink)) == FALSE, "gio sink start socket_new fail");

    /* parse_inet non-IP fallback to loopback (38). */
    g_object_set(gsrc, "address", "not-a-numeric-ip", "port", 0, NULL);
    CHECK(bsrc_c->start(GST_BASE_SRC(gsrc)) == TRUE, "gio src start non-IP fallback");

    /* create() buffer alloc fail (185), map fail (187-188), non-cancelled recv error (214-216). */
    g_fail_buf_alloc = 1;
    CHECK(psrc_c->create(GST_PUSH_SRC(gsrc), &out) == GST_FLOW_ERROR, "gio src alloc fail");
    g_fail_buf_map = 1;
    CHECK(psrc_c->create(GST_PUSH_SRC(gsrc), &out) == GST_FLOW_ERROR, "gio src map fail");
    g_fail_recv = 1;
    CHECK(psrc_c->create(GST_PUSH_SRC(gsrc), &out) == GST_FLOW_ERROR, "gio src recv fail");
    CHECK(bsrc_c->stop(GST_BASE_SRC(gsrc)) == TRUE, "gio src stop");

    /* Multicast address on gio src (132) & gio sink (463-464), plus sink map fail (486). */
    g_object_set(gsrc, "address", "224.0.0.1", "port", 0, "auto-multicast", TRUE, NULL);
    (void)bsrc_c->start(GST_BASE_SRC(gsrc));
    bsrc_c->stop(GST_BASE_SRC(gsrc));

    g_object_set(gsink, "host", "224.0.0.1", "port", 5004, "auto-multicast", TRUE, NULL);
    CHECK(bsink_c->start(GST_BASE_SINK(gsink)) == TRUE, "gio sink multicast start");
    g_fail_buf_map = 1;
    CHECK(bsink_c->render(GST_BASE_SINK(gsink), inbuf) == GST_FLOW_ERROR, "gio sink map fail");
    bsink_c->stop(GST_BASE_SINK(gsink));

    gst_buffer_unref(inbuf);
    gst_object_unref(gsrc);
    gst_object_unref(gsink);
}

/* Tiny dummy element with a "socket" prop (no "used-socket") and a "src" pad to exercise
 * inner_bound_port()'s else-if "socket" branch (139-140) and socket_local_port(NULL) (122). */
typedef struct {
    GstElement parent;
    GSocket *sock;
} SockOnlyElem;
typedef struct {
    GstElementClass parent_class;
} SockOnlyElemClass;
G_DEFINE_TYPE(SockOnlyElem, sock_only_elem, GST_TYPE_ELEMENT)
static GstStaticPadTemplate sock_src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static void sock_only_get_prop(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    SockOnlyElem *self = (SockOnlyElem *)o;
    if (id == 1)
        g_value_set_object(v, self->sock);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}
static void sock_only_elem_class_init(SockOnlyElemClass *k)
{
    G_OBJECT_CLASS(k)->get_property = sock_only_get_prop;
    g_object_class_install_property(
        G_OBJECT_CLASS(k), 1,
        g_param_spec_object("socket", "socket", "socket", G_TYPE_SOCKET, G_PARAM_READABLE));
    gst_element_class_add_static_pad_template(GST_ELEMENT_CLASS(k), &sock_src_tmpl);
}
static void sock_only_elem_init(SockOnlyElem *self)
{
    self->sock = NULL;
    gst_element_add_pad(GST_ELEMENT(self), gst_pad_new_from_static_template(&sock_src_tmpl, "src"));
}

static void test_wrap_faults(void)
{
    GstElement *src = gst_element_factory_make("nvdsudpsrc", "usrc");
    GstElement *sink = gst_element_factory_make("nvdsudpsink", "usink");
    CHECK(src && sink, "created nvdsudpsrc & nvdsudpsink");

    poke_invalid_prop(G_OBJECT(src));
    poke_invalid_prop(G_OBJECT(sink));

    /* Non-running multicast props on nvdsudpsrc (432, 437, 442). */
    g_object_set(src, "multicast-iface", "lo", "auto-multicast", TRUE, "loop", TRUE, NULL);

    /* parse_udp_uri NULL location branch (103). */
    g_fail_uri_loc = 1;
    g_object_set(src, "uri", "udp://127.0.0.1:5004", NULL);

    /* Direct READY_TO_NULL when inner==NULL hits drop_child(!e) (63). */
    GST_ELEMENT_GET_CLASS(src)->change_state(src, GST_STATE_CHANGE_READY_TO_NULL);

    /* Build failures on nvdsudpsrc: make==NULL (308, 333), bin_add==FALSE (314-316),
     * ghost_to==FALSE (319-320), plus re-entrant build (302). */
    g_make_mode = 1;
    CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "src make==NULL fails");
    g_make_mode = 0;

    g_fail_bin_add = 1;
    CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "src bin_add==FALSE fails");

    g_fail_ghost_target = 1;
    CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "src ghost_to==FALSE fails");

    CHECK(gst_element_set_state(src, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "src -> READY");
    CHECK(GST_ELEMENT_GET_CLASS(src)->change_state(src, GST_STATE_CHANGE_NULL_TO_READY) !=
              GST_STATE_CHANGE_FAILURE,
          "src re-entrant NULL_TO_READY hits built==TRUE");
    CHECK(gst_element_set_state(src, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "src -> NULL");

    /* Build failures on nvdsudpsink: make==NULL (835, 856), bin_add==FALSE (838-840),
     * ghost_to==FALSE (843-844), plus re-entrant build (829). */
    g_make_mode = 1;
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "sink make==NULL fails");
    g_make_mode = 0;

    g_fail_bin_add = 1;
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "sink bin_add==FALSE fails");

    g_fail_ghost_target = 1;
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "sink ghost_to==FALSE fails");

    CHECK(gst_element_set_state(sink, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "sink -> READY");
    CHECK(GST_ELEMENT_GET_CLASS(sink)->change_state(sink, GST_STATE_CHANGE_NULL_TO_READY) !=
              GST_STATE_CHANGE_FAILURE,
          "sink re-entrant NULL_TO_READY hits built==TRUE");
    CHECK(gst_element_set_state(sink, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "sink -> NULL");

    /* Exercise inner_bound_port()'s "socket" property fallback (139-140) + socket_local_port(NULL)
     * (122) by returning SockOnlyElem from wrapped make("udpsrc"). */
    g_object_set(src, "port", 0, NULL);
    g_make_mode = 2;
    CHECK(gst_element_set_state(src, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "src with SockOnlyElem -> READY");
    g_make_mode = 0;
    gint bound_port = -1;
    g_object_get(src, "port", &bound_port, NULL);
    CHECK(bound_port == 0, "inner_bound_port socket fallback with NULL sock returns 0");
    CHECK(gst_element_set_state(src, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "src -> NULL");

    gst_object_unref(src);
    gst_object_unref(sink);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();

    g_fail_reg = 1;
    CHECK(!gst_nv_dsudp_register(NULL), "register fails when nvdsudpsrc registration fails");
    CHECK(gst_nv_dsudp_register(NULL), "register succeeds");

    test_gio_elements();
    test_wrap_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdsudp faults ok\n");
    return 0;
}
