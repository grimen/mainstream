/* SPDX-License-Identifier: Apache-2.0 */
/* Public SEI metadata API; caller retains and detaches the payload at teardown. */
#include "gstnvdsseimeta.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
static const char *perf_names[] = {"gst_video_sei_meta_api_get_type", "gst_video_sei_meta_get_info",
                                   "gst_buffer_add_video_sei_meta",
                                   "gst_buffer_get_video_sei_meta"};
// These Itanium ABI names were obtained from compiling the public header into
// our own object file, not from inspecting a vendor binary.
static const char *abi_symbols[] = {"gst_video_sei_meta_api_get_type",
                                    "gst_video_sei_meta_get_info",
                                    "_Z29gst_buffer_add_video_sei_metaP10_GstBuffer",
                                    "_Z29gst_buffer_get_video_sei_metaP10_GstBuffer"};
static void *functions[4];
static __typeof__(&gst_video_sei_meta_api_get_type) get_type;
static __typeof__(&gst_video_sei_meta_get_info) get_info;
static __typeof__(&gst_buffer_add_video_sei_meta) add_meta;
static __typeof__(&gst_buffer_get_video_sei_meta) get_meta;
#define PERF_BINDING_POINTER(which) functions[which]
static const int perf_serial = 0;
struct perf_fixture {
    GstBuffer *buffer;
    GstVideoSEIMeta *meta, *result;
    guint8 *payload;
    GType type;
    const GstMetaInfo *info;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    for (unsigned i = 0; i < 4; ++i)
        functions[i] = dlsym(RTLD_DEFAULT, abi_symbols[i]);
    get_type = (__typeof__(get_type))functions[0];
    get_info = (__typeof__(get_info))functions[1];
    add_meta = (__typeof__(add_meta))functions[2];
    get_meta = (__typeof__(get_meta))functions[3];
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    if (!functions[which])
        fprintf(stderr, "missing SDK ABI: %s\n", abi_symbols[which]);
    assert(functions[which]);
    memset(f, 0, sizeof(*f));
    assert(get_type && get_info);
    (void)get_info();
    if (which >= 2) {
        f->buffer = gst_buffer_new();
        assert(f->buffer);
    }
    if (which == 3) {
        assert(add_meta);
        f->meta = add_meta(f->buffer);
        assert(f->meta);
        f->meta->sei_metadata_type = 0;
        f->meta->sei_metadata_size = 0;
        f->meta->sei_metadata_ptr = NULL;
    }
    if (which == 3) {
        f->payload = (guint8 *)g_malloc(64);
        memset(f->payload, 0x5a, 64);
        f->meta->sei_metadata_type = 7;
        f->meta->sei_metadata_size = 64;
        f->meta->sei_metadata_ptr = f->payload;
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->type = get_type();
            break;
        case 1:
            f->info = get_info();
            break;
        case 2:
            f->result = add_meta(f->buffer);
            break;
        case 3:
            f->result = get_meta(f->buffer);
            break;
    }
}
/* gstnvdsseimeta.h: the API type, its GstMetaInfo and the add/get pair are
 * one registered GstMeta; checks go through GStreamer's own meta lookup. */
static void check_registration(void)
{
    GType type = get_type();
    const GstMetaInfo *info = get_info();
    assert(type && g_type_name(type));
    assert(info && info == get_info() && info->api == type);
    assert(info->size >= sizeof(GstVideoSEIMeta));
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    check_registration();
    if (which == 0)
        assert(f->type == get_type());
    if (which == 1)
        assert(f->info == get_info());
    if (which == 2) {
        assert(f->result && f->result->meta.info == get_info());
        assert(gst_buffer_get_meta(f->buffer, get_type()) == &f->result->meta);
        assert(get_meta(f->buffer) == f->result);
        f->result->sei_metadata_type = 0;
        f->result->sei_metadata_size = 0;
        f->result->sei_metadata_ptr = NULL;
    }
    if (which == 3) {
        assert(f->result == f->meta && f->result->meta.info == get_info());
        assert(gst_buffer_get_meta(f->buffer, get_type()) == &f->result->meta);
        assert(f->result->sei_metadata_type == 7);
        assert(f->result->sei_metadata_size == 64 && f->result->sei_metadata_ptr == f->payload);
        for (guint i = 0; i < 64; ++i)
            assert(f->payload[i] == 0x5a);
        /* A buffer without the meta yields none. */
        GstBuffer *empty = gst_buffer_new();
        assert(empty && !get_meta(empty));
        gst_buffer_unref(empty);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    if (f->payload) {
        f->meta->sei_metadata_ptr = NULL;
        f->meta->sei_metadata_size = 0;
        g_free(f->payload);
    }
    if (f->buffer)
        gst_buffer_unref(f->buffer);
}
static void perf_repeat_invoke(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    assert(which < 2);
    if (which == 0) {
        auto fn = get_type;
        for (unsigned long j = 0; j < repeats; ++j)
            f->type = fn();
    }
    else {
        auto fn = get_info;
        for (unsigned long j = 0; j < repeats; ++j)
            f->info = fn();
    }
}
#define PERF_REPEAT_INVOKE perf_repeat_invoke
#include "bench_driver.h"
