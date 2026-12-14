/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvblender:
 * plugin module registration, invalid property IDs, host_blend NULL plane data,
 * ensure_src_started event-push failures (stream-start/caps/segment),
 * gst_buffer_new_allocate failure, fd/fa/fb gst_video_frame_map failures,
 * single-side CUDA_DEVICE surface rejection, MAX_PENDING_FRAMES overflow,
 * framerate-derived PTS tolerance, unlinked src push warning, invalid &
 * renegotiated caps (height/fps), and default sink event forwarding.
 */
#include "gstnvblender.h"
#include "nvbufsurface.h"

#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/video.h>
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

static int g_fail_buf_alloc = 0;
static int g_fail_vf_map_at = 0;
static int g_vf_null_data_at = 0;
static GstEventType g_fail_push_event = GST_EVENT_UNKNOWN;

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

gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags)
{
    if (g_fail_vf_map_at > 0 && --g_fail_vf_map_at == 0)
        return FALSE;
    gboolean ok = __real_gst_video_frame_map(frame, info, buf, flags);
    if (ok && g_vf_null_data_at > 0 && --g_vf_null_data_at == 0)
        frame->data[0] = NULL;
    return ok;
}

gboolean __real_gst_pad_push_event(GstPad *pad, GstEvent *event);
gboolean __wrap_gst_pad_push_event(GstPad *pad, GstEvent *event)
{
    if (g_fail_push_event != GST_EVENT_UNKNOWN && event &&
        GST_EVENT_TYPE(event) == g_fail_push_event) {
        g_fail_push_event = GST_EVENT_UNKNOWN;
        gst_event_unref(event);
        return FALSE;
    }
    return __real_gst_pad_push_event(pad, event);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!dl)
            exit(2);
        const void *(*get_desc)(void) =
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvblender_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvblender_register");
        int rc = (get_desc && get_desc() && reg) ? 0 : 3;
        if (rc == 0)
            reg();
        dlclose(dl);
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "plugin .so register child ok");
}

static GstBuffer *make_rgba(int w, int h, guint8 val)
{
    GstBuffer *b = __real_gst_buffer_new_allocate(NULL, (gsize)w * (gsize)h * 4, NULL);
    gst_buffer_memset(b, 0, val, (gsize)w * (gsize)h * 4);
    return b;
}

static GstFlowReturn sink_chain_ok(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)pad;
    (void)parent;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvblender_register(NULL), "register nvblender");

    GstElement *el = gst_element_factory_make("nvblender", "bl-edge");
    CHECK(el != NULL, "create nvblender");

    /* Invalid property IDs on set_property / get_property. */
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    GstPad *sink0 = gst_element_get_static_pad(el, "sink_0");
    GstPad *sink1 = gst_element_get_static_pad(el, "sink_1");
    GstPad *src = gst_element_get_static_pad(el, "src");

    GstPad *peer0 = gst_pad_new("peer0", GST_PAD_SRC);
    GstPad *peer1 = gst_pad_new("peer1", GST_PAD_SRC);
    GstPad *down = gst_pad_new("down", GST_PAD_SINK);
    gst_pad_set_chain_function(down, sink_chain_ok);
    gst_pad_set_active(peer0, TRUE);
    gst_pad_set_active(peer1, TRUE);
    gst_pad_set_active(down, TRUE);

    gst_element_set_state(el, GST_STATE_PLAYING);
    CHECK(gst_pad_link(peer0, sink0) == GST_PAD_LINK_OK, "link peer0");
    CHECK(gst_pad_link(peer1, sink1) == GST_PAD_LINK_OK, "link peer1");
    CHECK(gst_pad_link(src, down) == GST_PAD_LINK_OK, "link down");

    /* Invalid format caps (NV12 != RGBA) rejected directly by sink_event (334-335), plus default
     * event (TAG). */
    GstCaps *bad = gst_caps_from_string("video/x-raw,format=NV12,width=8,height=8,framerate=30/1");
    CHECK(!GST_PAD_EVENTFUNC(sink0)(sink0, GST_OBJECT(el), gst_event_new_caps(bad)),
          "non-RGBA caps rejected (334-335)");
    gst_caps_unref(bad);
    (void)gst_pad_send_event(sink0, gst_event_new_tag(gst_tag_list_new_empty()));

    /* Set valid RGBA 8x8 @ 30/1 caps on both sinks. */
    GstCaps *c8 = gst_caps_from_string("video/x-raw,format=RGBA,width=8,height=8,framerate=30/1");
    CHECK(gst_pad_push_event(peer0, gst_event_new_stream_start("s0")), "ss0");
    CHECK(gst_pad_push_event(peer1, gst_event_new_stream_start("s1")), "ss1");
    CHECK(gst_pad_push_event(peer0, gst_event_new_caps(c8)), "caps0");
    CHECK(gst_pad_push_event(peer1, gst_event_new_caps(c8)), "caps1");

    /* ensure_src_started failure cascade: STREAM_START (155), CAPS (163), SEGMENT (170), plus
     * chain error handling (305-307)! */
    const GstEventType evs[3] = {GST_EVENT_STREAM_START, GST_EVENT_CAPS, GST_EVENT_SEGMENT};
    for (int i = 0; i < 3; i++) {
        g_fail_push_event = evs[i];
        CHECK(gst_pad_push(peer0, make_rgba(8, 8, 10)) == GST_FLOW_OK, "push0");
        CHECK(gst_pad_push(peer1, make_rgba(8, 8, 20)) == GST_FLOW_ERROR,
              "ensure_src_started event fail returns ERROR");
    }

    /* Now let ensure_src_started succeed AND exercise framerate-derived PTS tolerance (283-285):
     * valid PTS, NONE duration, delta=10ms <= 16.6ms tolerance -> paired! */
    GstBuffer *b0 = make_rgba(8, 8, 100);
    GstBuffer *b1 = make_rgba(8, 8, 200);
    GST_BUFFER_PTS(b0) = 100 * GST_MSECOND;
    GST_BUFFER_PTS(b1) = 110 * GST_MSECOND;
    CHECK(gst_pad_push(peer0, b0) == GST_FLOW_OK, "fps-tolerance push0");
    CHECK(gst_pad_push(peer1, b1) == GST_FLOW_OK, "fps-tolerance push1");

    /* blend_pair faults:
     * 1) gst_buffer_new_allocate NULL (190)
     * 2) fd map fail (195-196)
     * 3) sb-only CUDA_DEVICE surface (201, 207-214)
     * 4) fa map fail (223-229, ma==FALSE)
     * 5) fb map fail after fa succeeds (225-226, ma==TRUE)
     * 6) host_blend NULL plane data (126). */
    g_fail_buf_alloc = 1;
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_ERROR, "alloc fail (190)");

    g_fail_vf_map_at = 1;
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_ERROR, "fd map fail (195-196)");

    {
        NvBufSurface fake_dev;
        memset(&fake_dev, 0, sizeof fake_dev);
        fake_dev.memType = NVBUF_MEM_CUDA_DEVICE;
        GstBuffer *bd = make_rgba(8, 8, 2);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                  g_quark_from_static_string("nvbufsurface"), &fake_dev, NULL);
        CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
        CHECK(gst_pad_push(peer1, bd) == GST_FLOW_ERROR, "sb-only CUDA_DEVICE fails (201)");
    }

    g_fail_vf_map_at = 2; /* 1=fd ok, 2=fa fail */
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_ERROR, "fa map fail (223)");

    g_fail_vf_map_at = 3; /* 1=fd ok, 2=fa ok, 3=fb fail -> unmaps fa! */
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_ERROR, "fb map fail (225-226)");

    g_vf_null_data_at = 2; /* fa->data[0] = NULL -> host_blend returns early (126) */
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_OK, "host_blend NULL data (126)");

    /* Caps renegotiation changing height (350), fps_n (351), fps_d (352). */
    GstCaps *c_h = gst_caps_from_string("video/x-raw,format=RGBA,width=8,height=12,framerate=30/1");
    GstCaps *c_fn =
        gst_caps_from_string("video/x-raw,format=RGBA,width=8,height=12,framerate=60/1");
    GstCaps *c_fd =
        gst_caps_from_string("video/x-raw,format=RGBA,width=8,height=12,framerate=60/7");
    CHECK(gst_pad_push_event(peer0, gst_event_new_caps(c_h)), "reneg height (350)");
    CHECK(gst_pad_push_event(peer0, gst_event_new_caps(c_fn)), "reneg fps_n (351)");
    CHECK(gst_pad_push_event(peer0, gst_event_new_caps(c_fd)), "reneg fps_d (352)");
    CHECK(gst_pad_push_event(peer0, gst_event_new_caps(c8)), "restore c8");
    gst_caps_unref(c_h);
    gst_caps_unref(c_fn);
    gst_caps_unref(c_fd);

    /* Unlink downstream so gst_pad_push returns NOT_LINKED -> hits line 317! */
    gst_pad_unlink(src, down);
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "p0 unlinked");
    CHECK(gst_pad_push(peer1, make_rgba(8, 8, 2)) == GST_FLOW_NOT_LINKED,
          "unlinked src push warning (317)");

    /* Overflow MAX_PENDING_FRAMES (64) on sink_0 without sink_1 (262-266). */
    for (int i = 0; i < 64; i++)
        CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_OK, "fill queue");
    CHECK(gst_pad_push(peer0, make_rgba(8, 8, 1)) == GST_FLOW_ERROR,
          "65th pending frame fails (262-266)");

    gst_caps_unref(c8);
    gst_element_set_state(el, GST_STATE_NULL);
    gst_object_unref(sink0);
    gst_object_unref(sink1);
    gst_object_unref(src);
    gst_object_unref(peer0);
    gst_object_unref(peer1);
    gst_object_unref(down);
    gst_object_unref(el);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvblender faults ok\n");
    return 0;
}
