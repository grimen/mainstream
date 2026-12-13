/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Receiving DMA-BUF memory must also create a usable device surface. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvbufsurface.h"

typedef struct {
    guint frames;
    guint imported;
    GstBuffer *held;
    NvBufSurface *held_surface;
    int held_fd;
} ProbeState;

static GstPadProbeReturn check_import(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeState *state = user;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvBufSurface *surface;
    GstMemory *memory;
    int fd;

    (void)pad;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    state->frames++;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                        g_quark_from_static_string("nvbufsurface"));
    memory = gst_buffer_n_memory(buffer) == 1 ? gst_buffer_peek_memory(buffer, 0) : NULL;
    if (!surface || !memory || !gst_is_dmabuf_memory(memory))
        return GST_PAD_PROBE_OK;
    fd = gst_dmabuf_memory_get_fd(memory);
    if (surface->memType != NVBUF_MEM_CUDA_DEVICE || surface->batchSize != 1 ||
        surface->numFilled != 1 || surface->surfaceList[0].width != 640 ||
        surface->surfaceList[0].height != 640 ||
        surface->surfaceList[0].colorFormat != NVBUF_COLOR_FORMAT_NV12)
        return GST_PAD_PROBE_OK;
    state->imported++;
    if (!state->held) {
        state->held = gst_buffer_ref(buffer);
        state->held_surface = surface;
        state->held_fd = fd;
    }
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn strip_video_metadata(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    (void)pad;
    (void)user;
    if (buffer) {
        GstVideoMeta *meta = gst_buffer_get_video_meta(buffer);
        if (meta)
            gst_buffer_remove_meta(buffer, (GstMeta *)meta);
    }
    return GST_PAD_PROBE_OK;
}

static gboolean reached_eos(GstElement *pipeline)
{
    GstMessage *message = gst_bus_timed_pop_filtered(GST_ELEMENT_BUS(pipeline), 10 * GST_SECOND,
                                                     GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    gboolean eos = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    if (message)
        gst_message_unref(message);
    return eos;
}

int main(int argc, char **argv)
{
    char socket_path[] = "/tmp/nvunixfd-surface-XXXXXX";
    gchar *producer_desc = NULL, *consumer_desc = NULL;
    GstElement *producer = NULL, *consumer = NULL, *source = NULL;
    GstPad *pad = NULL;
    GError *error = NULL;
    ProbeState state = {0};
    gboolean producer_eos, consumer_eos, lifetime_ok;
    int temp_fd, rc = 1;

    if (g_strcmp0(g_getenv("UNIXFD_DMABUF_ENABLE_HARDWARE"), "1") != 0 &&
        g_strcmp0(g_getenv("MAINSTREAM_REQUIRE_AMD"), "1") != 0) {
        puts("SKIP: surface import test requires explicit hardware opt-in");
        return 0;
    }
    gst_init(&argc, &argv);
    temp_fd = mkstemp(socket_path);
    if (temp_fd < 0)
        return 1;
    close(temp_fd);
    unlink(socket_path);
    producer_desc =
        g_strdup_printf("nvvideotestsrc num-buffers=12 ! "
                        "video/x-raw(memory:NVMM),format=NV12,width=640,height=640,framerate=6/1 ! "
                        "nvunixfdsink socket-path=%s sync=false",
                        socket_path);
    consumer_desc = g_strdup_printf("nvunixfdsrc name=source socket-path=%s ! "
                                    "fakesink sync=false",
                                    socket_path);
    producer = gst_parse_launch(producer_desc, &error);
    if (error || !producer)
        goto done;
    consumer = gst_parse_launch(consumer_desc, &error);
    if (error || !consumer)
        goto done;
    source = gst_bin_get_by_name(GST_BIN(consumer), "source");
    pad = source ? gst_element_get_static_pad(source, "src") : NULL;
    if (!pad)
        goto done;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, strip_video_metadata, NULL, NULL);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, check_import, &state, NULL);
    if (gst_element_set_state(producer, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE ||
        gst_element_set_state(consumer, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        goto done;
    producer_eos = reached_eos(producer);
    consumer_eos = reached_eos(consumer);
    gst_element_set_state(consumer, GST_STATE_NULL);
    gst_element_set_state(producer, GST_STATE_NULL);
    lifetime_ok =
        state.held && gst_buffer_n_memory(state.held) == 1 &&
        gst_dmabuf_memory_get_fd(gst_buffer_peek_memory(state.held, 0)) == state.held_fd &&
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(state.held),
                                  g_quark_from_static_string("nvbufsurface")) ==
            state.held_surface &&
        state.held_surface->surfaceList[0].width == 640;
    fprintf(stdout, "frames=%u imported=%u producer_eos=%d consumer_eos=%d lifetime=%d\n",
            state.frames, state.imported, producer_eos, consumer_eos, lifetime_ok);
    rc = !(state.frames == 12 && state.imported == 12 && producer_eos && consumer_eos &&
           lifetime_ok);

done:
    if (error) {
        fprintf(stderr, "%s\n", error->message);
        g_error_free(error);
    }
    if (consumer)
        gst_element_set_state(consumer, GST_STATE_NULL);
    if (producer)
        gst_element_set_state(producer, GST_STATE_NULL);
    if (state.held)
        gst_buffer_unref(state.held);
    if (pad)
        gst_object_unref(pad);
    if (source)
        gst_object_unref(source);
    if (consumer)
        gst_object_unref(consumer);
    if (producer)
        gst_object_unref(producer);
    g_free(producer_desc);
    g_free(consumer_desc);
    unlink(socket_path);
    return rc;
}
