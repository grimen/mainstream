/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Latency family contract: includes/nvds_latency_meta.h +
 * includes/nvds_latency_meta_internal.h, plus the Apache call sites that pin
 * the parts the headers leave open:
 *  - gstnvstreammux_pads.cpp add_component_latency_metadata: the NvDsUserMeta
 *    returned by nvds_set_input_system_timestamp is dereferenced whenever
 *    `nvds_enable_latency_measurement || nvds_latency_measurement_silent`;
 *    copy/release are installed as NvDsMetaCopyFunc/ReleaseFunc on user meta;
 *    the decoder reference meta is a GstReferenceTimestampMeta whose reference
 *    caps carry component_name (string), frame_num (int), in_timestamp and
 *    out_timestamp (double).
 *  - deepstream_app.c latency_measurement_buf_prob: NvDsFrameLatencyInfo array
 *    sized for the batch; return value = number of filled entries.
 * NvDsFrameLatencyInfo.latency is milliseconds (header), so system timestamps
 * are milliseconds too.
 *
 * Usage: test_latency_meta off|on|silent|component
 * The mode picks the environment before the first API call, so the checks
 * hold whether the library reads the variables once or on every call.
 * With every switch off, the headers do not say whether stamps are attached,
 * so "off" checks only the getters, timestamps and the copy/release pair.
 */
#include "gstnvdsmeta.h"
#include "nvds_audio_meta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include "nvdsmeta.h"

#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* nvds_acquire_user_meta_from_pool (includes/nvdsmeta.h) does not promise a
 * non-NULL result. The test links with --wrap of it so a pool that cannot
 * give one can be stood in. */
NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
static gboolean g_no_user_meta;
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_no_user_meta)
        return NULL;
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)

#define ENV_ENABLE "NVDS_ENABLE_LATENCY_MEASUREMENT"
#define ENV_SILENT "NVDS_LATENCY_MEASUREMENT_SILENT"
#define ENV_COMP "NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT"

/* Generous upper slack for loaded CI runners (ms). */
#define SLACK_MS 2000.0

static GstBuffer *new_batch_buffer(guint max_frames, NvDsBatchMeta **out)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *b = nvds_create_batch_meta(max_frames);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;
    b->base_meta.batch_meta = b;
    if (out)
        *out = b;
    return buf;
}

static NvDsFrameMeta *add_frame(NvDsBatchMeta *b, guint source_id, gint frame_num, guint pad)
{
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    f->source_id = source_id;
    f->pad_index = pad;
    f->frame_num = frame_num;
    f->batch_id = b->num_frames_in_batch;
    nvds_add_frame_meta_to_batch(b, f);
    return f;
}

static gboolean in_batch_user_list(NvDsBatchMeta *b, NvDsUserMeta *um)
{
    for (NvDsUserMetaList *l = b->batch_user_meta_list; l; l = l->next)
        if (l->data == um)
            return TRUE;
    return FALSE;
}

static void check_env_getters(const char *mode)
{
    gboolean en = nvds_get_enable_latency_measurement();
    gboolean si = nvds_get_latency_measurement_silent();
    gboolean co = nvds_get_enable_per_component_latency_measurement();
    CHECK(en == nvds_enable_latency_measurement, "macro == getter (enable)");
    CHECK(si == nvds_latency_measurement_silent, "macro == getter (silent)");
    CHECK(co == nvds_enable_component_latency_measurement, "macro == getter (component)");
    if (!strcmp(mode, "off")) {
        CHECK(!en, "enable FALSE when " ENV_ENABLE " not exported");
        CHECK(!si, "silent FALSE when " ENV_SILENT " not exported");
        CHECK(!co, "component FALSE when " ENV_COMP " not exported");
    }
    else if (!strcmp(mode, "on")) {
        CHECK(en, "enable TRUE when " ENV_ENABLE " exported");
        CHECK(!si, "silent FALSE when " ENV_SILENT " not exported");
    }
    else if (!strcmp(mode, "silent")) {
        CHECK(si, "silent TRUE when " ENV_SILENT " exported");
        CHECK(!en, "enable FALSE when " ENV_ENABLE " not exported");
    }
    else if (!strcmp(mode, "component")) {
        CHECK(co, "component TRUE when " ENV_COMP " exported");
        CHECK(!si, "silent FALSE when " ENV_SILENT " not exported");
    }
}

static void test_system_timestamp(void)
{
    gdouble t1 = nvds_get_current_system_timestamp();
    g_usleep(50 * 1000);
    gdouble t2 = nvds_get_current_system_timestamp();
    CHECK(t1 > 0.0, "system timestamp positive");
    CHECK(t2 - t1 >= 45.0, "system timestamp in ms: 50 ms sleep >= 45 units");
    CHECK(t2 - t1 <= 50.0 + SLACK_MS, "system timestamp in ms: 50 ms sleep not seconds/us scale");
}

static void test_metadata_ptr_copy_release(void)
{
    NvDsMetaCompLatency *p = (NvDsMetaCompLatency *)nvds_set_latency_metadata_ptr();
    CHECK(p != NULL, "nvds_set_latency_metadata_ptr allocates");
    if (!p)
        return;
    NvDsMetaCompLatency zero;
    memset(&zero, 0, sizeof zero);
    CHECK(memcmp(p, &zero, sizeof zero) == 0, "fresh latency payload zeroed");

    g_strlcpy(p->component_name, "comp-x", MAX_COMPONENT_LEN);
    p->in_system_timestamp = 11.5;
    p->out_system_timestamp = 12.5;
    p->source_id = 3;
    p->frame_num = 9;
    p->pad_index = 2;
    p->num_sub_comps = 1;
    g_strlcpy(p->sub_comp_latencies[0].sub_comp_name, "sub", MAX_COMPONENT_LEN);

    /* NvDsMetaCopyFunc on user meta receives the NvDsUserMeta (demux
     * copy_user_meta: copy_func(src_user_meta, NULL)). */
    NvDsUserMeta um;
    memset(&um, 0, sizeof um);
    um.base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
    um.user_meta_data = p;
    NvDsMetaCompLatency *c = (NvDsMetaCompLatency *)nvds_copy_latency_meta(&um, NULL);
    CHECK(c != NULL && c != p, "copy returns a new payload");
    if (c)
        CHECK(memcmp(c, p, sizeof *p) == 0, "copy is field-for-field equal");

    NvDsUserMeta um2 = um;
    um2.user_meta_data = c;
    nvds_release_latency_meta(&um2, NULL); /* frees the copy (ASan/valgrind) */
    nvds_release_latency_meta(&um, NULL);  /* frees the original */
    CHECK(!um2.user_meta_data && !um.user_meta_data, "released latency payload pointers cleared");
}

static void test_input_output_timestamp(void)
{
    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(2, &b);

    gdouble before = nvds_get_current_system_timestamp();
    gchar name[] = "dsexample0";
    NvDsUserMeta *um = nvds_set_input_system_timestamp(buf, name);
    gdouble after = nvds_get_current_system_timestamp();
    CHECK(um != NULL, "set_input returns NvDsUserMeta when measurement enabled");
    if (um) {
        CHECK(um->base_meta.meta_type == NVDS_LATENCY_MEASUREMENT_META, "meta type");
        CHECK(um->base_meta.copy_func != NULL && um->base_meta.release_func != NULL,
              "copy/release installed so batch copies carry latency");
        CHECK(in_batch_user_list(b, um), "attached to batch_user_meta_list");
        NvDsMetaCompLatency *l = (NvDsMetaCompLatency *)um->user_meta_data;
        CHECK(l != NULL, "user_meta_data is NvDsMetaCompLatency");
        if (l) {
            CHECK(!strcmp(l->component_name, "dsexample0"), "component_name");
            CHECK(l->in_system_timestamp >= before && l->in_system_timestamp <= after,
                  "in_system_timestamp = now");
            CHECK(l->out_system_timestamp == 0.0, "out not set yet");

            g_usleep(5 * 1000);
            gdouble b2 = nvds_get_current_system_timestamp();
            CHECK(nvds_set_output_system_timestamp(buf, name), "set_output TRUE");
            gdouble a2 = nvds_get_current_system_timestamp();
            CHECK(l->out_system_timestamp >= b2 && l->out_system_timestamp <= a2,
                  "out_system_timestamp = now");
            CHECK(l->out_system_timestamp >= l->in_system_timestamp, "out >= in");
        }
    }

    gchar other[] = "not-an-attached-component";
    CHECK(!nvds_set_output_system_timestamp(buf, other), "set_output FALSE for unknown component");

    NvDsUserMeta *older = nvds_set_input_system_timestamp(buf, name);
    NvDsUserMeta *newer = nvds_set_input_system_timestamp(buf, name);
    CHECK(older && newer, "repeated component input stamps attached");
    if (older && newer) {
        NvDsMetaCompLatency *a = older->user_meta_data;
        NvDsMetaCompLatency *z = newer->user_meta_data;
        a->in_system_timestamp = after + 100.0;
        z->in_system_timestamp = after + 200.0;
        /* Applications may already hold the public recursive batch lock. */
        nvds_acquire_meta_lock(b);
        CHECK(nvds_set_output_system_timestamp(buf, name), "output accepts held batch lock");
        nvds_release_meta_lock(b);
        CHECK(a->out_system_timestamp == 0.0 && z->out_system_timestamp > 0.0,
              "latest open component stamp selected");
        CHECK(nvds_set_output_system_timestamp(buf, name), "older open stamp remains available");
        CHECK(a->out_system_timestamp > 0.0, "remaining open component stamp selected");
        z->out_system_timestamp = 1.0;
        CHECK(nvds_set_output_system_timestamp(buf, name), "closed component can be restamped");
        CHECK(z->out_system_timestamp > 1.0, "latest closed component stamp selected");
    }

    /* Names longer than MAX_COMPONENT_LEN are truncated and terminated. */
    gchar longname[MAX_COMPONENT_LEN * 2];
    memset(longname, 'a', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    NvDsUserMeta *uml = nvds_set_input_system_timestamp(buf, longname);
    CHECK(uml != NULL, "set_input with long name");
    if (uml) {
        NvDsMetaCompLatency *l = (NvDsMetaCompLatency *)uml->user_meta_data;
        CHECK(strlen(l->component_name) == MAX_COMPONENT_LEN - 1, "long name truncated + NUL");
        CHECK(!strncmp(l->component_name, longname, MAX_COMPONENT_LEN - 1), "long name prefix");
        CHECK(nvds_set_output_system_timestamp(buf, longname), "output matches truncated name");
        CHECK(l->out_system_timestamp > 0, "truncated component receives output stamp");
    }

    /* Buffers without NvDsBatchMeta: nothing to attach to. */
    GstBuffer *plain = gst_buffer_new();
    CHECK(nvds_set_input_system_timestamp(plain, name) == NULL, "set_input NULL w/o batch meta");
    CHECK(!nvds_set_output_system_timestamp(plain, name), "set_output FALSE w/o batch meta");
    NvDsFrameLatencyInfo li[2];
    CHECK(nvds_measure_buffer_latency(plain, li) == 0, "measure 0 w/o batch meta");
    gst_buffer_unref(plain);

    gst_buffer_unref(buf);
}

/* Per-frame latency meta the way nvstreammux attaches it. */
static NvDsMetaCompLatency *add_frame_latency(GstBuffer *buf, const char *comp, guint source_id,
                                              guint frame_num, guint pad, gdouble in, gdouble out)
{
    gchar name[MAX_COMPONENT_LEN];
    g_strlcpy(name, comp, sizeof name);
    NvDsUserMeta *um = nvds_set_input_system_timestamp(buf, name);
    if (!um)
        return NULL;
    NvDsMetaCompLatency *l = (NvDsMetaCompLatency *)um->user_meta_data;
    l->in_system_timestamp = in;
    l->out_system_timestamp = out;
    l->source_id = source_id;
    l->frame_num = frame_num;
    l->pad_index = pad;
    return l;
}

static const NvDsFrameLatencyInfo *find_src(const NvDsFrameLatencyInfo *li, guint n, guint src)
{
    for (guint i = 0; i < n; i++)
        if (li[i].source_id == src)
            return &li[i];
    return NULL;
}

static void test_measure_buffer_latency(void)
{
    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(4, &b);
    add_frame(b, 0, 5, 0);
    add_frame(b, 1, 7, 1);

    gdouble t0 = nvds_get_current_system_timestamp();
    /* source 0: decoder stamp (first component) + muxer stamp */
    CHECK(add_frame_latency(buf, "nvv4l2decoder0", 0, 5, 0, t0 - 50.0, t0 - 40.0) != NULL,
          "decoder latency meta");
    CHECK(add_frame_latency(buf, "nvstreammux-mux", 0, 5, 0, t0 - 20.0, t0 - 10.0) != NULL,
          "mux latency meta src0");
    /* source 1: muxer stamp only */
    CHECK(add_frame_latency(buf, "nvstreammux-mux", 1, 7, 1, t0 - 30.0, t0 - 10.0) != NULL,
          "mux latency meta src1");
    /* stamp for a frame that is not in this batch (e.g. demuxed away) */
    CHECK(add_frame_latency(buf, "nvstreammux-mux", 2, 9, 2, t0 - 500.0, t0 - 400.0) != NULL,
          "latency meta for absent frame");
    /* batch-level component stamp (plugin transform) */
    gchar pgie[] = "primary_gie";
    CHECK(nvds_set_input_system_timestamp(buf, pgie) != NULL, "component stamp");
    CHECK(nvds_set_output_system_timestamp(buf, pgie), "component out stamp");

    NvDsFrameLatencyInfo li[4];
    memset(li, 0xab, sizeof li);
    gdouble before = nvds_get_current_system_timestamp();
    guint n = nvds_measure_buffer_latency(buf, li);
    gdouble after = nvds_get_current_system_timestamp();
    CHECK(n == 2, "one entry per frame present in the batch");

    const NvDsFrameLatencyInfo *s0 = find_src(li, n, 0);
    const NvDsFrameLatencyInfo *s1 = find_src(li, n, 1);
    CHECK(s0 != NULL && s1 != NULL, "entries for both sources");
    CHECK(find_src(li, n, 2) == NULL, "no entry for frame absent from batch");
    if (s0) {
        CHECK(s0->frame_num == 5, "src0 frame_num");
        CHECK(fabs(s0->comp_in_timestamp - (t0 - 50.0)) < 1e-6,
              "src0 comp_in_timestamp = decoder input");
        CHECK(s0->latency >= before - (t0 - 50.0) && s0->latency <= after - (t0 - 50.0),
              "src0 latency = now - decoder input (ms)");
    }
    if (s1) {
        CHECK(s1->frame_num == 7, "src1 frame_num");
        CHECK(fabs(s1->comp_in_timestamp - (t0 - 30.0)) < 1e-6,
              "src1 comp_in_timestamp = first component input");
        CHECK(s1->latency >= before - (t0 - 30.0) && s1->latency <= after - (t0 - 30.0),
              "src1 latency = now - first input (ms)");
    }

    /* A batch without any latency metadata reports nothing. */
    NvDsBatchMeta *b2 = NULL;
    GstBuffer *buf2 = new_batch_buffer(2, &b2);
    add_frame(b2, 0, 1, 0);
    CHECK(nvds_measure_buffer_latency(buf2, li) == 0, "no latency meta -> 0 entries");
    gst_buffer_unref(buf2);

    /* The latency user meta survives a GstBuffer copy (NvDsBatchMeta deep copy
     * runs copy_func) and the copy is independent. */
    GstBuffer *cp = gst_buffer_copy(buf);
    NvDsBatchMeta *cb = gst_buffer_get_nvds_batch_meta(cp);
    CHECK(cb != NULL && cb != b, "copied buffer has its own batch meta");
    if (cb) {
        guint nlat = 0;
        for (NvDsUserMetaList *l = cb->batch_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)l->data;
            if (um->base_meta.meta_type == NVDS_LATENCY_MEASUREMENT_META)
                nlat++;
        }
        CHECK(nlat == 5, "all latency metas copied");
        CHECK(nvds_measure_buffer_latency(cp, li) == 2, "measure on copy");
    }
    gst_buffer_unref(cp);
    gst_buffer_unref(buf);
}

static void test_reference_timestamp_meta(void)
{
    GstBuffer *buf = gst_buffer_new();
    gchar dec[] = "nvv4l2decoder";
    gdouble before = nvds_get_current_system_timestamp();
    nvds_add_reference_timestamp_meta(buf, dec, 42);
    gdouble after = nvds_get_current_system_timestamp();

    GstReferenceTimestampMeta *m = gst_buffer_get_reference_timestamp_meta(buf, NULL);
    CHECK(m != NULL, "GstReferenceTimestampMeta attached");
    if (m && m->reference) {
        const GstStructure *s = gst_caps_get_structure(m->reference, 0);
        const gchar *cn = gst_structure_get_string(s, "component_name");
        gint fn = -1;
        gdouble in = -1, out = -1;
        CHECK(cn && !strcmp(cn, "nvv4l2decoder"), "component_name field");
        CHECK(gst_structure_get_int(s, "frame_num", &fn) && fn == 42, "frame_num field (int)");
        CHECK(gst_structure_get_double(s, "in_timestamp", &in), "in_timestamp field (double)");
        CHECK(gst_structure_get_double(s, "out_timestamp", &out), "out_timestamp field (double)");
        CHECK(in >= before && in <= after, "in_timestamp is a system timestamp");
        CHECK(out >= in && out <= after, "out_timestamp >= in_timestamp");
    }
    else {
        CHECK(0, "reference caps present");
    }
    gst_buffer_unref(buf);
}

/* Invalid arguments are refused the way the header return values allow:
 * no meta, FALSE, zero entries. */
static void test_invalid_arguments(void)
{
    gchar name[] = "dsexample0";
    NvDsFrameLatencyInfo li[1];
    CHECK(nvds_set_input_system_timestamp(NULL, name) == NULL, "set_input NULL buffer");
    CHECK(!nvds_set_output_system_timestamp(NULL, name), "set_output NULL buffer");
    CHECK(nvds_measure_buffer_latency(NULL, li) == 0, "measure NULL buffer");
    nvds_add_reference_timestamp_meta(NULL, name, 1); /* tolerated */

    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(1, &b);
    add_frame(b, 0, 1, 0);
    NvDsMetaCompLatency *l = NULL;
    NvDsUserMeta *um = nvds_set_input_system_timestamp(buf, name);
    if (um) {
        l = (NvDsMetaCompLatency *)um->user_meta_data;
        l->source_id = 0;
        l->frame_num = 1;
    }
    CHECK(!nvds_set_output_system_timestamp(buf, NULL), "set_output NULL component name");
    CHECK(l && l->out_system_timestamp == 0.0, "NULL component name stamps nothing");
    CHECK(nvds_measure_buffer_latency(buf, NULL) == 0, "measure without an output array");
    gst_buffer_unref(buf);

    /* The copy/release pair on a user meta without a payload. */
    NvDsUserMeta empty;
    memset(&empty, 0, sizeof empty);
    empty.base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
    CHECK(nvds_copy_latency_meta(&empty, NULL) == NULL, "copy of an empty user meta");
    CHECK(nvds_copy_latency_meta(NULL, NULL) == NULL, "copy of NULL");
    nvds_release_latency_meta(&empty, NULL);
    nvds_release_latency_meta(NULL, NULL);
}

/* Other user metadata on the same batch is not latency metadata: it is never
 * stamped, never measured and never printed. */
static void test_foreign_user_meta(void)
{
    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(2, &b);
    add_frame(b, 4, 2, 0);
    NvDsUserMeta *foreign = nvds_acquire_user_meta_from_pool(b);
    foreign->base_meta.meta_type = NVDS_USER_META;
    foreign->user_meta_data = NULL;
    nvds_add_user_meta_to_batch(b, foreign);

    gchar name[] = "dsexample0";
    CHECK(!nvds_set_output_system_timestamp(buf, name),
          "set_output FALSE when only foreign user meta exists");
    NvDsFrameLatencyInfo li[2];
    CHECK(nvds_measure_buffer_latency(buf, li) == 0, "foreign user meta is not measured");

    gdouble t0 = nvds_get_current_system_timestamp();
    NvDsMetaCompLatency *l = add_frame_latency(buf, name, 4, 2, 0, t0 - 10.0, 0.0);
    CHECK(l != NULL, "latency meta beside foreign meta");
    CHECK(nvds_set_output_system_timestamp(buf, name), "set_output finds latency beside foreign");
    CHECK(l && l->out_system_timestamp >= t0, "latency entry stamped, not the foreign one");
    CHECK(foreign->user_meta_data == NULL, "foreign user meta untouched");
    CHECK(nvds_measure_buffer_latency(buf, li) == 1, "one frame measured beside foreign meta");
    CHECK(li[0].source_id == 4 && li[0].frame_num == 2, "measured frame identity");
    gst_buffer_unref(buf);
}

/* nvstreammux_audio batches carry NvDsAudioFrameMeta; their frames are
 * measured like video frames. */
static void test_audio_batch_latency(void)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *b = nvds_create_audio_batch_meta(2);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;
    b->base_meta.batch_meta = b;
    NvDsAudioFrameMeta *f = nvds_acquire_audio_frame_meta_from_pool(b);
    f->source_id = 6;
    f->frame_num = 11;
    f->batch_id = 0;
    nvds_add_audio_frame_meta_to_audio_batch(b, f);

    gdouble t0 = nvds_get_current_system_timestamp();
    CHECK(add_frame_latency(buf, "audiodecoder", 6, 11, 0, t0 - 40.0, t0 - 35.0) != NULL,
          "audio decoder latency meta");
    CHECK(add_frame_latency(buf, "nvstreammux-mux", 6, 11, 0, t0 - 30.0, t0 - 20.0) != NULL,
          "audio mux latency meta");
    NvDsFrameLatencyInfo li[2];
    gdouble before = nvds_get_current_system_timestamp();
    guint n = nvds_measure_buffer_latency(buf, li);
    gdouble after = nvds_get_current_system_timestamp();
    CHECK(n == 1, "one entry for the audio frame");
    if (n == 1) {
        CHECK(li[0].source_id == 6 && li[0].frame_num == 11, "audio frame identity");
        CHECK(fabs(li[0].comp_in_timestamp - (t0 - 40.0)) < 1e-6,
              "audio comp_in_timestamp = decoder input");
        CHECK(li[0].latency >= before - (t0 - 40.0) && li[0].latency <= after - (t0 - 40.0),
              "audio latency = now - decoder input (ms)");
    }
    gst_buffer_unref(buf);
}

/* The latest decoder reference stamp on a buffer, as nvstreammux reads it
 * (last GstReferenceTimestampMeta wins). */
static gboolean last_reference(GstBuffer *buf, const gchar **name, gint *frame, gdouble *in,
                               gdouble *out)
{
    gpointer state = NULL;
    GstMeta *gm;
    gboolean found = FALSE;
    while ((gm = gst_buffer_iterate_meta(buf, &state))) {
        if (gm->info->api != GST_REFERENCE_TIMESTAMP_META_API_TYPE)
            continue;
        GstCaps *ref = ((GstReferenceTimestampMeta *)gm)->reference;
        if (gst_caps_is_empty(ref))
            continue;
        const GstStructure *s = gst_caps_get_structure(ref, 0);
        *name = gst_structure_get_string(s, "component_name");
        gst_structure_get_int(s, "frame_num", frame);
        gst_structure_get_double(s, "in_timestamp", in);
        gst_structure_get_double(s, "out_timestamp", out);
        found = TRUE;
    }
    return found;
}

/* A decoder stamps its input buffer, and GstVideoDecoder carries that meta to
 * the output buffer, which the decoder stamps again. The stamp nvstreammux
 * reads must then span decoder input to decoder output. */
static void test_reference_timestamp_restamp(void)
{
    GstBuffer *buf = gst_buffer_new();
    gchar dec[] = "nvv4l2decoder";

    /* an unrelated reference timestamp already on the buffer stays as it is */
    GstCaps *ntp = gst_caps_new_empty_simple("timestamp/x-ntp");
    gst_buffer_add_reference_timestamp_meta(buf, ntp, 5 * GST_SECOND, GST_CLOCK_TIME_NONE);
    gst_caps_unref(ntp);
    GstCaps *none = gst_caps_new_empty();
    gst_buffer_add_reference_timestamp_meta(buf, none, 6 * GST_SECOND, GST_CLOCK_TIME_NONE);
    gst_caps_unref(none);

    nvds_add_reference_timestamp_meta(buf, dec, 7);
    const gchar *name = NULL;
    gint frame = -1;
    gdouble in1 = -1, out1 = -1;
    CHECK(last_reference(buf, &name, &frame, &in1, &out1), "decoder input stamp attached");
    g_usleep(5 * 1000);
    nvds_add_reference_timestamp_meta(buf, dec, 8);
    gdouble in2 = -1, out2 = -1;
    CHECK(last_reference(buf, &name, &frame, &in2, &out2), "decoder output stamp present");
    CHECK(name && !strcmp(name, dec), "stamp read by the muxer is the decoder's");
    CHECK(frame == 8, "frame_num is the output frame id");
    CHECK(in2 == in1, "in_timestamp kept from the decoder input");
    CHECK(out2 >= in2 + 4.0, "out_timestamp taken at the decoder output");

    guint unrelated = 0;
    GstCaps *ntp_again = gst_caps_new_empty_simple("timestamp/x-ntp");
    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta_filtered(buf, &state,
                                                  GST_REFERENCE_TIMESTAMP_META_API_TYPE))) {
        GstReferenceTimestampMeta *rm = (GstReferenceTimestampMeta *)gm;
        if (rm->timestamp == 5 * GST_SECOND)
            unrelated += gst_caps_is_equal(rm->reference, ntp_again);
        if (rm->timestamp == 6 * GST_SECOND)
            unrelated += gst_caps_is_empty(rm->reference);
    }
    gst_caps_unref(ntp_again);
    CHECK(unrelated == 2, "unrelated reference timestamps untouched");

    /* another component's stamp is separate */
    gchar other[] = "audiodecoder";
    nvds_add_reference_timestamp_meta(buf, other, 1);
    CHECK(last_reference(buf, &name, &frame, &in2, &out2), "second component stamp");
    CHECK(name && !strcmp(name, other) && frame == 1, "second component reads back");

    /* GStreamer metas go only on writable buffers. */
    GstBuffer *shared = gst_buffer_new();
    gst_buffer_ref(shared);
    nvds_add_reference_timestamp_meta(shared, dec, 1);
    CHECK(gst_buffer_get_reference_timestamp_meta(shared, NULL) == NULL,
          "no stamp on a non-writable buffer");
    gst_buffer_unref(shared);
    gst_buffer_unref(shared);
    gst_buffer_unref(buf);
}

/* NvDsBatchMeta.frame_meta_list is a public GList: an application may hold
 * a NULL entry or a meta of its own type there. Only video and audio frame
 * metas are frames; the others are skipped, the frames around them are
 * still measured. The foreign meta is allocated at exactly
 * sizeof(NvDsBaseMeta) so reading it as an NvDsFrameMeta is out of bounds
 * (an ASan build reports it). */
static void test_foreign_frame_list_entries(void)
{
    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(4, &b);
    add_frame(b, 3, 21, 0);
    NvDsBaseMeta *foreign = g_malloc0(sizeof(NvDsBaseMeta));
    foreign->meta_type = (NvDsMetaType)(NVDS_START_USER_META + 1);
    foreign->batch_meta = b;
    b->frame_meta_list = g_list_append(b->frame_meta_list, NULL);
    b->frame_meta_list = g_list_append(b->frame_meta_list, foreign);
    add_frame(b, 4, 22, 1);

    gdouble t0 = nvds_get_current_system_timestamp();
    CHECK(add_frame_latency(buf, "nvv4l2decoder0", 3, 21, 0, t0 - 30.0, t0 - 25.0) != NULL,
          "latency meta for frame before the foreign entries");
    CHECK(add_frame_latency(buf, "nvv4l2decoder1", 4, 22, 1, t0 - 60.0, t0 - 55.0) != NULL,
          "latency meta for frame after the foreign entries");
    /* A latency stamp that would match whatever the foreign meta reads as
     * source 0, frame 0. */
    CHECK(add_frame_latency(buf, "nvv4l2decoder2", 0, 0, 2, t0 - 90.0, t0 - 85.0) != NULL,
          "latency meta for source 0 frame 0");

    NvDsFrameLatencyInfo li[4];
    memset(li, 0, sizeof li);
    guint n = nvds_measure_buffer_latency(buf, li);
    CHECK(n == 2, "only the two frame metas are measured");
    const NvDsFrameLatencyInfo *s3 = find_src(li, n, 3);
    const NvDsFrameLatencyInfo *s4 = find_src(li, n, 4);
    CHECK(s3 && s3->frame_num == 21 && fabs(s3->comp_in_timestamp - (t0 - 30.0)) < 1e-6,
          "frame before the foreign entries");
    CHECK(s4 && s4->frame_num == 22 && fabs(s4->comp_in_timestamp - (t0 - 60.0)) < 1e-6,
          "frame after the foreign entries");
    CHECK(find_src(li, n, 0) == NULL, "no entry for the foreign meta");

    /* The batch release returns frame metas to their pool: take the
     * application's entries back out first. */
    b->frame_meta_list = g_list_remove(b->frame_meta_list, NULL);
    b->frame_meta_list = g_list_remove(b->frame_meta_list, foreign);
    g_free(foreign);
    gst_buffer_unref(buf);
}

/* When no user meta can be acquired there is nothing to stamp:
 * nvds_set_input_system_timestamp returns NULL and leaves the batch as it
 * was. */
static void test_no_user_meta(void)
{
    NvDsBatchMeta *b = NULL;
    GstBuffer *buf = new_batch_buffer(1, &b);
    add_frame(b, 0, 1, 0);
    gchar name[] = "primary_gie";
    g_no_user_meta = TRUE;
    NvDsUserMeta *um = nvds_set_input_system_timestamp(buf, name);
    g_no_user_meta = FALSE;
    CHECK(um == NULL, "no user meta: no stamp");
    CHECK(b->batch_user_meta_list == NULL, "no user meta: batch unchanged");
    CHECK(!nvds_set_output_system_timestamp(buf, name), "no input stamp to close");
    gst_buffer_unref(buf);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "on";
    g_unsetenv(ENV_ENABLE);
    g_unsetenv(ENV_SILENT);
    g_unsetenv(ENV_COMP);
    if (!strcmp(mode, "on"))
        g_setenv(ENV_ENABLE, "1", TRUE);
    else if (!strcmp(mode, "silent"))
        g_setenv(ENV_SILENT, "1", TRUE);
    else if (!strcmp(mode, "component"))
        g_setenv(ENV_COMP, "1", TRUE);
    else if (strcmp(mode, "off") != 0) {
        fprintf(stderr, "usage: %s off|on|silent|component\n", argv[0]);
        return 2;
    }
    gst_init(&argc, &argv);

    check_env_getters(mode);
    test_system_timestamp();
    test_metadata_ptr_copy_release();
    if (strcmp(mode, "off") != 0) {
        test_reference_timestamp_meta();
        test_input_output_timestamp();
        test_measure_buffer_latency();
        test_invalid_arguments();
        test_foreign_user_meta();
        test_audio_batch_latency();
        test_reference_timestamp_restamp();
        test_foreign_frame_list_entries();
        test_no_user_meta();
    }

    if (fails) {
        fprintf(stderr, "\n%d FAILURES (mode %s)\n", fails, mode);
        return 1;
    }
    printf("latency meta conformance tests passed (mode %s)\n", mode);
    return 0;
}
