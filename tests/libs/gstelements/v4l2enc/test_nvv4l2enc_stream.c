/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Bitstream-level checks for nvv4l2h264enc / nvv4l2h265enc / nvv4l2h26xenc on the
 * software path (no VA device). Every assertion is taken from the DeepStream
 * Gst-nvvideo4linux2 encoder property contract, the H.264 / H.265 syntax
 * (Rec. ITU-T H.264 7.3, H.265 7.3) or the GStreamer video encoder rules
 * (force-key-unit events, EOS drain). Output is parsed and decoded with
 * avdec_h264 / avdec_h265.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvv4l2enc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

/* ---- captured stream ---- */

typedef struct {
    GPtrArray *aus;  /* GBytes*, one per output buffer (alignment=au) */
    GArray *keyflag; /* gboolean: buffer lacks GST_BUFFER_FLAG_DELTA_UNIT */
    GstCaps *caps;   /* caps on the encoder src pad */
    gboolean eos;
} Stream;

static void stream_init(Stream *s)
{
    s->aus = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    s->keyflag = g_array_new(FALSE, TRUE, sizeof(gboolean));
    s->caps = NULL;
    s->eos = FALSE;
}

static void stream_clear(Stream *s)
{
    g_ptr_array_unref(s->aus);
    g_array_unref(s->keyflag);
    if (s->caps)
        gst_caps_unref(s->caps);
}

static gsize stream_bytes(const Stream *s)
{
    gsize total = 0;
    for (guint i = 0; i < s->aus->len; i++)
        total += g_bytes_get_size(g_ptr_array_index(s->aus, i));
    return total;
}

static GstElement *build(const char *desc)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    if (!pipe || err) {
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        if (pipe)
            gst_object_unref(pipe);
        return NULL;
    }
    return pipe;
}

/* Runs a pipeline holding an appsink named "out" to EOS and collects its buffers. */
static gboolean run_collect(GstElement *pipe, Stream *s)
{
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    GstBus *bus = gst_element_get_bus(pipe);
    gboolean ok = gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    CHECK(ok, "pipeline reaches PLAYING");
    while (ok) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 20 * GST_SECOND);
        if (!sample)
            break;
        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
            g_ptr_array_add(s->aus, g_bytes_new(map.data, map.size));
            gst_buffer_unmap(buf, &map);
        }
        gboolean key = !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
        g_array_append_val(s->keyflag, key);
        if (!s->caps && gst_sample_get_caps(sample))
            s->caps = gst_caps_copy(gst_sample_get_caps(sample));
        gst_sample_unref(sample);
    }
    s->eos = ok && gst_app_sink_is_eos(GST_APP_SINK(sink));
    GstMessage *err = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    if (err) {
        GError *e = NULL;
        gst_message_parse_error(err, &e, NULL);
        fprintf(stderr, "pipeline error: %s\n", e ? e->message : "?");
        g_clear_error(&e);
        gst_message_unref(err);
        ok = FALSE;
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(sink);
    return ok && s->eos;
}

static gboolean encode(const char *desc, Stream *s)
{
    GstElement *pipe = build(desc);
    if (!pipe)
        return FALSE;
    gboolean ok = run_collect(pipe, s);
    gst_object_unref(pipe);
    return ok;
}

static gchar *src_desc(guint n, const char *pattern, gint w, gint h)
{
    return g_strdup_printf("videotestsrc num-buffers=%u pattern=%s ! "
                           "video/x-raw,format=I420,width=%d,height=%d,framerate=30/1",
                           n, pattern, w, h);
}

/* ---- Annex-B / NAL helpers ---- */

typedef struct {
    const guint8 *p;
    gsize n;
} Nal;

/* Splits one Annex-B access unit into NAL units (payload after the start code). */
static guint split_nals(GBytes *au, Nal *out, guint max)
{
    gsize size = 0;
    const guint8 *d = g_bytes_get_data(au, &size);
    guint count = 0;
    gsize i = 0;
    gssize start = -1;
    while (i + 3 <= size) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if (start >= 0 && count < max) {
                gsize end = i;
                while (end > (gsize)start && d[end - 1] == 0)
                    end--;
                out[count].p = d + start;
                out[count].n = end - start;
                count++;
            }
            i += 3;
            start = (gssize)i;
            continue;
        }
        i++;
    }
    if (start >= 0 && (gsize)start < size && count < max) {
        out[count].p = d + start;
        out[count].n = size - start;
        count++;
    }
    return count;
}

static guint h264_type(const Nal *n)
{
    return n->n ? (n->p[0] & 0x1f) : 0;
}

static guint h265_type(const Nal *n)
{
    return n->n ? ((n->p[0] >> 1) & 0x3f) : 0;
}

/* Index of the first NAL of type t in the AU, or -1. */
static gint find_nal(GBytes *au, gboolean hevc, guint t)
{
    Nal nals[64];
    guint n = split_nals(au, nals, G_N_ELEMENTS(nals));
    for (guint i = 0; i < n; i++) {
        guint ty = hevc ? h265_type(&nals[i]) : h264_type(&nals[i]);
        if (ty == t)
            return (gint)i;
    }
    return -1;
}

static gboolean au_is_idr(GBytes *au, gboolean hevc)
{
    if (!hevc)
        return find_nal(au, FALSE, 5) >= 0;
    return find_nal(au, TRUE, 19) >= 0 || find_nal(au, TRUE, 20) >= 0; /* IDR_W_RADL/N_LP */
}

typedef gboolean (*AuPred)(GBytes *au, gboolean hevc);

static GArray *positions(const Stream *s, gboolean hevc, AuPred pred)
{
    GArray *a = g_array_new(FALSE, FALSE, sizeof(guint));
    for (guint i = 0; i < s->aus->len; i++) {
        if (pred(g_ptr_array_index(s->aus, i), hevc))
            g_array_append_val(a, i);
    }
    return a;
}

static GArray *idr_positions(const Stream *s, gboolean hevc)
{
    return positions(s, hevc, au_is_idr);
}

static gint slice_type(const Nal *nal);

/* Intra picture: H.265 IRAP (NAL types 16..21: BLA/IDR/CRA); H.264 IDR or only I slices. */
static gboolean au_is_intra(GBytes *au, gboolean hevc)
{
    Nal nals[64];
    guint n = split_nals(au, nals, G_N_ELEMENTS(nals));
    guint slices = 0, intra = 0;
    for (guint i = 0; i < n; i++) {
        if (hevc) {
            guint t = h265_type(&nals[i]);
            if (t >= 16 && t <= 21)
                return TRUE;
            continue;
        }
        guint t = h264_type(&nals[i]);
        if (t == 5)
            return TRUE;
        if (t == 1) {
            slices++;
            if (slice_type(&nals[i]) == 2)
                intra++;
        }
    }
    return slices > 0 && slices == intra;
}

/* ---- RBSP bit reader (H.264 7.2 / 9.1 Exp-Golomb) ---- */

typedef struct {
    guint8 *d;
    gsize n;
    gsize bit;
    gboolean bad;
} Bits;

static void bits_from_nal(Bits *b, const Nal *nal, gsize header_bytes)
{
    b->d = g_malloc(nal->n + 1);
    b->n = 0;
    b->bit = 0;
    b->bad = FALSE;
    guint zeros = 0;
    for (gsize i = header_bytes; i < nal->n; i++) {
        if (zeros >= 2 && nal->p[i] == 3) {
            zeros = 0;
            continue; /* emulation_prevention_three_byte */
        }
        zeros = nal->p[i] == 0 ? zeros + 1 : 0;
        b->d[b->n++] = nal->p[i];
    }
}

static guint rd_u(Bits *b, guint k)
{
    guint v = 0;
    for (guint i = 0; i < k; i++) {
        if (b->bit >= b->n * 8) {
            b->bad = TRUE;
            return 0;
        }
        v = (v << 1) | ((b->d[b->bit / 8] >> (7 - b->bit % 8)) & 1);
        b->bit++;
    }
    return v;
}

static guint rd_ue(Bits *b)
{
    guint lz = 0;
    while (!b->bad && rd_u(b, 1) == 0 && lz < 32)
        lz++;
    if (lz >= 32) {
        b->bad = TRUE;
        return 0;
    }
    return ((1u << lz) - 1) + rd_u(b, lz);
}

static gint rd_se(Bits *b)
{
    guint k = rd_ue(b);
    return (k & 1) ? (gint)((k + 1) / 2) : -(gint)(k / 2);
}

typedef struct {
    guint profile_idc;
    guint log2_max_frame_num;
    guint poc_type;
    guint log2_max_poc_lsb;
    guint frame_mbs_only;
    gboolean ok;
} H264Sps;

typedef struct {
    guint entropy_coding_mode;
    guint bottom_field_pic_order;
    guint weighted_pred;
    guint weighted_bipred;
    gint pic_init_qp;
    guint redundant_pic_cnt_present;
    gboolean ok;
} H264Pps;

static void parse_sps(const Nal *nal, H264Sps *sps)
{
    Bits b;
    memset(sps, 0, sizeof(*sps));
    bits_from_nal(&b, nal, 1);
    sps->profile_idc = rd_u(&b, 8);
    rd_u(&b, 16); /* constraint flags + level_idc */
    rd_ue(&b);    /* seq_parameter_set_id */
    static const guint high[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};
    for (guint i = 0; i < G_N_ELEMENTS(high); i++) {
        if (sps->profile_idc != high[i])
            continue;
        if (rd_ue(&b) == 3) /* chroma_format_idc */
            rd_u(&b, 1);
        rd_ue(&b);
        rd_ue(&b);
        rd_u(&b, 1);
        if (rd_u(&b, 1)) /* seq_scaling_matrix_present_flag: not parsed */
            b.bad = TRUE;
        break;
    }
    sps->log2_max_frame_num = rd_ue(&b) + 4;
    sps->poc_type = rd_ue(&b);
    if (sps->poc_type == 0)
        sps->log2_max_poc_lsb = rd_ue(&b) + 4;
    else if (sps->poc_type == 1)
        b.bad = TRUE; /* not emitted by the encoders under test */
    rd_ue(&b);        /* max_num_ref_frames */
    rd_u(&b, 1);      /* gaps_in_frame_num_value_allowed_flag */
    rd_ue(&b);        /* pic_width_in_mbs_minus1 */
    rd_ue(&b);        /* pic_height_in_map_units_minus1 */
    sps->frame_mbs_only = rd_u(&b, 1);
    sps->ok = !b.bad;
    g_free(b.d);
}

static void parse_pps(const Nal *nal, H264Pps *pps)
{
    Bits b;
    memset(pps, 0, sizeof(*pps));
    bits_from_nal(&b, nal, 1);
    rd_ue(&b); /* pps id */
    rd_ue(&b); /* sps id */
    pps->entropy_coding_mode = rd_u(&b, 1);
    pps->bottom_field_pic_order = rd_u(&b, 1);
    if (rd_ue(&b) != 0) /* num_slice_groups_minus1 */
        b.bad = TRUE;
    rd_ue(&b);
    rd_ue(&b);
    pps->weighted_pred = rd_u(&b, 1);
    pps->weighted_bipred = rd_u(&b, 2);
    pps->pic_init_qp = 26 + rd_se(&b);
    rd_se(&b);   /* pic_init_qs */
    rd_se(&b);   /* chroma_qp_index_offset */
    rd_u(&b, 1); /* deblocking_filter_control_present_flag */
    rd_u(&b, 1); /* constrained_intra_pred_flag */
    pps->redundant_pic_cnt_present = rd_u(&b, 1);
    pps->ok = !b.bad;
    g_free(b.d);
}

/* slice_type % 5 of an H.264 slice NAL (7.3.3), or -1. */
static gint slice_type(const Nal *nal)
{
    Bits b;
    bits_from_nal(&b, nal, 1);
    rd_ue(&b);
    gint t = (gint)(rd_ue(&b) % 5);
    gboolean bad = b.bad;
    g_free(b.d);
    return bad ? -1 : t;
}

/* SliceQPY = 26 + pic_init_qp_minus26 + slice_qp_delta (7.4.3), or -1. */
static gint slice_qp(const Nal *nal, const H264Sps *sps, const H264Pps *pps)
{
    Bits b;
    guint nal_type = nal->p[0] & 0x1f;
    guint ref_idc = (nal->p[0] >> 5) & 3;
    gboolean idr = nal_type == 5;
    bits_from_nal(&b, nal, 1);
    rd_ue(&b); /* first_mb_in_slice */
    guint st = rd_ue(&b) % 5;
    rd_ue(&b); /* pps id */
    rd_u(&b, sps->log2_max_frame_num);
    gboolean field = FALSE;
    if (!sps->frame_mbs_only && (field = rd_u(&b, 1)))
        rd_u(&b, 1);
    if (idr)
        rd_ue(&b);
    if (sps->poc_type == 0) {
        rd_u(&b, sps->log2_max_poc_lsb);
        if (pps->bottom_field_pic_order && !field)
            rd_se(&b);
    }
    if (pps->redundant_pic_cnt_present)
        rd_ue(&b);
    if (st == 1)
        rd_u(&b, 1); /* direct_spatial_mv_pred_flag */
    if (st == 0 || st == 1 || st == 3) {
        if (rd_u(&b, 1)) { /* num_ref_idx_active_override_flag */
            rd_ue(&b);
            if (st == 1)
                rd_ue(&b);
        }
    }
    for (guint list = 0; list < (st == 1 ? 2u : 1u); list++) {
        if (st == 2 || st == 4)
            break;
        if (rd_u(&b, 1)) { /* ref_pic_list_modification_flag */
            guint idc;
            do {
                idc = rd_ue(&b);
                if (idc != 3)
                    rd_ue(&b);
            } while (idc != 3 && !b.bad);
        }
    }
    if ((pps->weighted_pred && (st == 0 || st == 3)) || (pps->weighted_bipred == 1 && st == 1))
        b.bad = TRUE; /* pred_weight_table: not parsed */
    if (ref_idc) {
        if (idr) {
            rd_u(&b, 2);
        }
        else if (rd_u(&b, 1)) {
            guint op;
            do {
                op = rd_ue(&b);
                if (op == 1 || op == 3)
                    rd_ue(&b);
                if (op == 2)
                    rd_ue(&b);
                if (op == 3 || op == 6)
                    rd_ue(&b);
                if (op == 4)
                    rd_ue(&b);
            } while (op != 0 && !b.bad);
        }
    }
    if (pps->entropy_coding_mode && st != 2 && st != 4)
        rd_ue(&b); /* cabac_init_idc */
    gint qp = pps->pic_init_qp + rd_se(&b);
    gboolean bad = b.bad;
    g_free(b.d);
    return bad ? -1 : qp;
}

static gboolean first_nal_of(const Stream *s, gboolean hevc, guint t, Nal *out)
{
    for (guint i = 0; i < s->aus->len; i++) {
        Nal nals[64];
        guint n = split_nals(g_ptr_array_index(s->aus, i), nals, G_N_ELEMENTS(nals));
        for (guint k = 0; k < n; k++) {
            guint ty = hevc ? h265_type(&nals[k]) : h264_type(&nals[k]);
            if (ty == t) {
                *out = nals[k];
                return TRUE;
            }
        }
    }
    return FALSE;
}

/* ---- decode back with avdec ---- */

static guint decode_count(const Stream *s, gboolean hevc, gint *w, gint *h)
{
    gchar *desc = g_strdup_printf(
        "appsrc name=in format=time caps=\"%s, stream-format=byte-stream\" ! %s ! %s ! "
        "appsink name=out sync=false",
        hevc ? "video/x-h265" : "video/x-h264", hevc ? "h265parse" : "h264parse",
        hevc ? "avdec_h265" : "avdec_h264");
    GstElement *pipe = build(desc);
    g_free(desc);
    if (!pipe)
        return 0;
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "in");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    for (guint i = 0; i < s->aus->len; i++) {
        GBytes *au = g_ptr_array_index(s->aus, i);
        GstBuffer *buf = gst_buffer_new_wrapped_bytes(au);
        GST_BUFFER_PTS(buf) = gst_util_uint64_scale(i, GST_SECOND, 30);
        gst_app_src_push_buffer(GST_APP_SRC(src), buf);
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    guint frames = 0;
    *w = *h = 0;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 20 * GST_SECOND);
        if (!sample)
            break;
        GstVideoInfo info;
        if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample))) {
            *w = GST_VIDEO_INFO_WIDTH(&info);
            *h = GST_VIDEO_INFO_HEIGHT(&info);
        }
        frames++;
        gst_sample_unref(sample);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(pipe);
    return frames;
}

static void check_decodes(const Stream *s, gboolean hevc, guint frames, gint w, gint h,
                          const char *label)
{
    gint dw = 0, dh = 0;
    guint n = decode_count(s, hevc, &dw, &dh);
    if (n != frames || dw != w || dh != h) {
        fprintf(stderr, "FAIL %s: decoded %u frames %dx%d, want %u frames %dx%d\n", label, n, dw,
                dh, frames, w, h);
        g_fail++;
    }
}

/* ---- tests ---- */

/* Basic contract: N raw frames in → N byte-stream AUs out, first AU is a decodable IDR with its
 * parameter sets, and the stream decodes back to N frames of the input size. */
static void test_h264_encodes_decodable_stream(void)
{
    gchar *src = src_desc(10, "smpte", 320, 240);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false ! appsink name=out "
                                  "sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "h264 encode reaches EOS");
    CHECK(s.aus->len == 10, "h264: one AU per input frame");
    const GstStructure *st = s.caps ? gst_caps_get_structure(s.caps, 0) : NULL;
    CHECK(st && gst_structure_has_name(st, "video/x-h264"), "h264 caps");
    CHECK(st && g_strcmp0(gst_structure_get_string(st, "stream-format"), "byte-stream") == 0,
          "h264 byte-stream");
    CHECK(st && g_strcmp0(gst_structure_get_string(st, "alignment"), "au") == 0, "h264 au");
    if (s.aus->len) {
        GBytes *au0 = g_ptr_array_index(s.aus, 0);
        gint sps = find_nal(au0, FALSE, 7), pps = find_nal(au0, FALSE, 8),
             idr = find_nal(au0, FALSE, 5);
        CHECK(sps >= 0 && pps >= 0 && idr >= 0 && sps < idr && pps < idr,
              "first AU carries SPS, PPS then an IDR slice");
        CHECK(g_array_index(s.keyflag, gboolean, 0), "first AU not flagged DELTA_UNIT");
    }
    check_decodes(&s, FALSE, 10, 320, 240, "h264 decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);
}

static void test_h265_encodes_decodable_stream(void)
{
    gchar *src = src_desc(8, "smpte", 320, 240);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h265enc hw-encode=false ! appsink name=out "
                                  "sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "h265 encode reaches EOS");
    CHECK(s.aus->len == 8, "h265: one AU per input frame");
    const GstStructure *st = s.caps ? gst_caps_get_structure(s.caps, 0) : NULL;
    CHECK(st && gst_structure_has_name(st, "video/x-h265"), "h265 caps");
    if (s.aus->len) {
        GBytes *au0 = g_ptr_array_index(s.aus, 0);
        CHECK(find_nal(au0, TRUE, 32) >= 0 && find_nal(au0, TRUE, 33) >= 0 &&
                  find_nal(au0, TRUE, 34) >= 0,
              "first H.265 AU carries VPS, SPS, PPS");
        CHECK(au_is_idr(au0, TRUE), "first H.265 AU is IDR");
        Nal sps;
        if (first_nal_of(&s, TRUE, 33, &sps) && sps.n > 4) {
            /* nal header (2) + vps_id/max_sub_layers/nesting (1), then profile_space(2)
             * tier(1) profile_idc(5). Profile=0 is Main (profile_idc 1). */
            CHECK((sps.p[3] & 0x1f) == 1, "H.265 SPS general_profile_idc is Main");
        }
    }
    check_decodes(&s, TRUE, 8, 320, 240, "h265 decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);
}

/* nvv4l2h26xenc emits whichever coded format downstream asks for. */
static void test_h26x_follows_downstream_caps(void)
{
    static const struct {
        const char *filter;
        gboolean hevc;
    } cases[] = {{"video/x-h265", TRUE}, {"video/x-h264", FALSE}};
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        gchar *src = src_desc(4, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! nvv4l2h26xenc hw-encode=false ! %s ! appsink "
                                      "name=out sync=false",
                                      src, cases[i].filter);
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "h26x encode reaches EOS");
        const GstStructure *st = s.caps ? gst_caps_get_structure(s.caps, 0) : NULL;
        CHECK(st && gst_structure_has_name(st, cases[i].filter), "h26x caps follow downstream");
        CHECK(s.aus->len == 4 && au_is_idr(g_ptr_array_index(s.aus, 0), cases[i].hevc),
              "h26x first AU is an IDR of the requested codec");
        check_decodes(&s, cases[i].hevc, 4, 160, 128, cases[i].filter);
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* nvv4l2h26xenc linked to its H.265 consumer only after it reached READY still emits the
 * coded format downstream asks for. */
static void test_h26x_follows_caps_linked_after_ready(void)
{
    gchar *src = src_desc(4, "smpte", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h26xenc name=enc hw-encode=false "
                                  "capsfilter name=cf caps=video/x-h265 ! appsink name=out "
                                  "sync=false",
                                  src);
    GstElement *pipe = build(desc);
    g_free(desc);
    g_free(src);
    if (!pipe)
        return;
    GstElement *enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    GstElement *cf = gst_bin_get_by_name(GST_BIN(pipe), "cf");
    CHECK(gst_element_set_state(enc, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "h26x READY before link");
    CHECK(gst_element_link(enc, cf), "link h26x to the H.265 consumer in READY");
    Stream s;
    stream_init(&s);
    CHECK(run_collect(pipe, &s), "h26x linked-after-READY encode");
    const GstStructure *st = s.caps ? gst_caps_get_structure(s.caps, 0) : NULL;
    CHECK(st && gst_structure_has_name(st, "video/x-h265"), "h26x linked after READY: H.265 caps");
    CHECK(s.aus->len == 4 && au_is_idr(g_ptr_array_index(s.aus, 0), TRUE),
          "h26x linked after READY: first AU is an H.265 IDR");
    if (s.aus->len)
        check_decodes(&s, TRUE, 4, 160, 128, "h26x linked after READY decode");
    stream_clear(&s);
    gst_object_unref(cf);
    gst_object_unref(enc);
    gst_object_unref(pipe);
}

static void check_gaps(const Stream *s, gboolean hevc, AuPred pred, guint interval,
                       const char *label)
{
    GArray *idr = positions(s, hevc, pred);
    gboolean ok = idr->len > 0 && g_array_index(idr, guint, 0) == 0;
    guint prev = 0;
    for (guint i = 1; i < idr->len; i++) {
        guint at = g_array_index(idr, guint, i);
        if (at - prev > interval)
            ok = FALSE;
        prev = at;
    }
    if (s->aus->len && (s->aus->len - 1) - prev >= interval)
        ok = FALSE;
    for (guint i = 0; i < idr->len; i++) {
        guint at = g_array_index(idr, guint, i);
        if (!g_array_index(s->keyflag, gboolean, at))
            ok = FALSE;
    }
    if (!ok) {
        fprintf(stderr, "FAIL %s: key AUs at", label);
        for (guint i = 0; i < idr->len; i++)
            fprintf(stderr, " %u", g_array_index(idr, guint, i));
        fprintf(stderr, " of %u AUs, want gap <= %u\n", s->aus->len, interval);
        g_fail++;
    }
    g_array_unref(idr);
}

/* iframeinterval: an intra picture at least every N frames. */
static void test_iframeinterval_places_keyframes(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        gchar *src = src_desc(16, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! %s hw-encode=false iframeinterval=5 ! appsink "
                                      "name=out sync=false",
                                      src, hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "iframeinterval encode");
        CHECK(s.aus->len == 16, "iframeinterval AU count");
        check_gaps(&s, hevc, au_is_intra, 5,
                   hevc ? "h265 iframeinterval=5" : "h264 iframeinterval=5");
        check_decodes(&s, hevc, 16, 160, 128, "iframeinterval decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* idrinterval: an IDR at least every N frames, even with a longer I-frame interval. */
static void test_idrinterval_places_idrs(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        gchar *src = src_desc(13, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! %s hw-encode=false iframeinterval=30 idrinterval=4 ! "
                                      "appsink name=out sync=false",
                                      src, hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "idrinterval encode");
        check_gaps(&s, hevc, au_is_idr, 4, hevc ? "h265 idrinterval=4" : "h264 idrinterval=4");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* Index of the first coded slice NAL in an AU (H.264 types 1..5, H.265 VCL types 0..31). */
static gint first_slice(GBytes *au, gboolean hevc)
{
    Nal nals[64];
    guint n = split_nals(au, nals, G_N_ELEMENTS(nals));
    for (guint i = 0; i < n; i++) {
        guint t = hevc ? h265_type(&nals[i]) : h264_type(&nals[i]);
        if (hevc ? t < 32 : (t >= 1 && t <= 5))
            return (gint)i;
    }
    return -1;
}

/* insert-sps-pps: every intra (IDR / IRAP) AU repeats the parameter sets ahead of its slices. */
static void test_insert_sps_pps_before_each_idr(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        gchar *src = src_desc(12, "smpte", 160, 128);
        gchar *desc =
            g_strdup_printf("%s ! %s hw-encode=false iframeinterval=4 insert-sps-pps=true ! "
                            "appsink name=out sync=false",
                            src, hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "insert-sps-pps encode");
        GArray *key = positions(&s, hevc, au_is_intra);
        CHECK(key->len >= 3, "insert-sps-pps: several intra AUs in 12 frames at interval 4");
        for (guint i = 0; i < key->len; i++) {
            GBytes *au = g_ptr_array_index(s.aus, g_array_index(key, guint, i));
            gint slice = first_slice(au, hevc);
            gint sps = find_nal(au, hevc, hevc ? 33 : 7);
            gint pps = find_nal(au, hevc, hevc ? 34 : 8);
            gboolean ok = slice >= 0 && sps >= 0 && pps >= 0 && sps < slice && pps < slice;
            if (hevc) {
                gint vps = find_nal(au, TRUE, 32);
                ok = ok && vps >= 0 && vps < slice;
            }
            CHECK(ok, hevc ? "H.265 intra AU has VPS/SPS/PPS first"
                           : "H.264 intra AU has SPS/PPS first");
        }
        g_array_unref(key);
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* insert-aud: every AU starts with an access unit delimiter (H.264 type 9, H.265 type 35). */
static void test_insert_aud_starts_each_au(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        gchar *src = src_desc(6, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! %s hw-encode=false insert-aud=true ! appsink "
                                      "name=out sync=false",
                                      src, hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "insert-aud encode");
        CHECK(s.aus->len == 6, "insert-aud AU count");
        for (guint i = 0; i < s.aus->len; i++) {
            gint aud = find_nal(g_ptr_array_index(s.aus, i), hevc, hevc ? 35 : 9);
            /* The first AU too: it carries the parameter sets, which follow the AUD
             * (H.264 7.4.1.2.3, H.265 7.4.2.4.4). */
            CHECK(aud == 0, hevc ? "H.265 AU begins with AUD" : "H.264 AU begins with AUD");
        }
        check_decodes(&s, hevc, 6, 160, 128, "insert-aud decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* Profile: SPS profile_idc is Baseline 66 / Main 77 / High 100 (H.264 Annex A). */
static void test_h264_profile_in_sps(void)
{
    static const struct {
        gint value;
        guint idc;
        const char *caps;
    } profiles[] = {{0, 66, "baseline"}, {2, 77, "main"}, {4, 100, "high"}};
    for (guint i = 0; i < G_N_ELEMENTS(profiles); i++) {
        gchar *src = src_desc(3, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=%d ! appsink "
                                      "name=out sync=false",
                                      src, profiles[i].value);
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "profile encode");
        Nal nal;
        H264Sps sps = {0};
        if (first_nal_of(&s, FALSE, 7, &nal))
            parse_sps(&nal, &sps);
        if (sps.profile_idc != profiles[i].idc) {
            fprintf(stderr, "FAIL Profile=%d: SPS profile_idc %u, want %u\n", profiles[i].value,
                    sps.profile_idc, profiles[i].idc);
            g_fail++;
        }
        const GstStructure *st = s.caps ? gst_caps_get_structure(s.caps, 0) : NULL;
        CHECK(st && g_strcmp0(gst_structure_get_string(st, "profile"), profiles[i].caps) == 0,
              "src caps profile matches Profile");
        check_decodes(&s, FALSE, 3, 160, 128, "profile decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* disable-cabac: PPS entropy_coding_mode_flag is 0 (CAVLC) instead of 1 (CABAC) on High. */
static void test_disable_cabac_selects_cavlc(void)
{
    for (int disable = 0; disable < 2; disable++) {
        gchar *src = src_desc(3, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=4 "
                                      "disable-cabac=%s ! appsink name=out sync=false",
                                      src, disable ? "true" : "false");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "cabac encode");
        Nal nal;
        H264Pps pps = {0};
        if (first_nal_of(&s, FALSE, 8, &nal))
            parse_pps(&nal, &pps);
        CHECK(pps.ok, "PPS parses");
        CHECK(pps.entropy_coding_mode == (disable ? 0u : 1u),
              disable ? "disable-cabac=true gives CAVLC" : "High profile default is CABAC");
        check_decodes(&s, FALSE, 3, 160, 128, "cabac decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* num-B-Frames: B slices appear; the stream still decodes to every input frame. */
static void test_num_b_frames_emits_b_slices(void)
{
    gchar *src = src_desc(20, "ball", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=2 num-B-Frames=2 ! "
                                  "appsink name=out sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "B-frame encode");
    guint b_slices = 0;
    for (guint i = 0; i < s.aus->len; i++) {
        Nal nals[64];
        guint n = split_nals(g_ptr_array_index(s.aus, i), nals, G_N_ELEMENTS(nals));
        for (guint k = 0; k < n; k++) {
            if (h264_type(&nals[k]) == 1 && slice_type(&nals[k]) == 1)
                b_slices++;
        }
    }
    CHECK(b_slices > 0, "num-B-Frames=2 produces B slices");
    check_decodes(&s, FALSE, 20, 160, 128, "B-frame decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);

    /* Default num-B-Frames=0: no B slices. */
    src = src_desc(20, "ball", 160, 128);
    desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=2 ! appsink name=out "
                           "sync=false",
                           src);
    stream_init(&s);
    CHECK(encode(desc, &s), "no-B encode");
    b_slices = 0;
    for (guint i = 0; i < s.aus->len; i++) {
        Nal nals[64];
        guint n = split_nals(g_ptr_array_index(s.aus, i), nals, G_N_ELEMENTS(nals));
        for (guint k = 0; k < n; k++) {
            if (h264_type(&nals[k]) == 1 && slice_type(&nals[k]) == 1)
                b_slices++;
        }
    }
    CHECK(b_slices == 0, "num-B-Frames=0 produces no B slices");
    stream_clear(&s);
    g_free(desc);
    g_free(src);
}

/* ---- key-unit requests mid-stream ---- */

typedef enum { KEY_DOWNSTREAM_EVENT, KEY_UPSTREAM_EVENT, KEY_FORCE_IDR, KEY_FORCE_INTRA } KeyHow;

typedef struct {
    GstElement *enc;
    guint seen;
    guint at;
    KeyHow how;
} KeyCtx;

static GstPadProbeReturn key_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    KeyCtx *k = data;
    (void)info;
    if (k->seen++ != k->at)
        return GST_PAD_PROBE_OK;
    switch (k->how) {
        case KEY_DOWNSTREAM_EVENT:
            gst_pad_send_event(
                pad, gst_video_event_new_downstream_force_key_unit(
                         GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, TRUE, 0));
            break;
        case KEY_UPSTREAM_EVENT: {
            GstPad *src = gst_element_get_static_pad(k->enc, "src");
            gst_pad_send_event(
                src, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
            gst_object_unref(src);
            break;
        }
        case KEY_FORCE_IDR:
            g_object_set(k->enc, "force-idr", TRUE, NULL);
            break;
        case KEY_FORCE_INTRA:
            g_object_set(k->enc, "force-intra", TRUE, NULL);
            break;
    }
    return GST_PAD_PROBE_OK;
}

/* A key-unit request before frame 7 (no natural keyframe for 1000 frames) yields an IDR at
 * frame 7: GstVideoEncoder force-key-unit events and the force-idr / force-intra properties. */
static void test_force_key_unit_mid_stream(void)
{
    static const struct {
        KeyHow how;
        const char *label;
        gboolean hevc;
    } cases[] = {
        {KEY_DOWNSTREAM_EVENT, "downstream force-key-unit event", FALSE},
        {KEY_UPSTREAM_EVENT, "upstream force-key-unit event", FALSE},
        {KEY_FORCE_IDR, "force-idr property", FALSE},
        {KEY_FORCE_INTRA, "force-intra property", FALSE},
        {KEY_FORCE_IDR, "H.265 force-idr property", TRUE},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        gchar *src = src_desc(12, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! %s name=enc hw-encode=false iframeinterval=1000 "
                                      "idrinterval=1000 ! appsink name=out sync=false",
                                      src, cases[i].hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        GstElement *pipe = build(desc);
        g_free(desc);
        g_free(src);
        if (!pipe)
            continue;
        KeyCtx k = {gst_bin_get_by_name(GST_BIN(pipe), "enc"), 0, 7, cases[i].how};
        GstPad *sink = gst_element_get_static_pad(k.enc, "sink");
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, key_probe, &k, NULL);
        gst_object_unref(sink);
        Stream s;
        stream_init(&s);
        CHECK(run_collect(pipe, &s), "force-key encode");
        GArray *idr = idr_positions(&s, cases[i].hevc);
        gboolean ok = s.aus->len == 12 && idr->len == 2 && g_array_index(idr, guint, 0) == 0 &&
                      g_array_index(idr, guint, 1) == 7 && g_array_index(s.keyflag, gboolean, 7);
        if (!ok) {
            fprintf(stderr, "FAIL %s: %u AUs, IDR at", cases[i].label, s.aus->len);
            for (guint j = 0; j < idr->len; j++)
                fprintf(stderr, " %u", g_array_index(idr, guint, j));
            fprintf(stderr, " (want 0 7)\n");
            g_fail++;
        }
        g_array_unref(idr);
        stream_clear(&s);
        gst_object_unref(k.enc);
        gst_object_unref(pipe);
    }
}

/* ---- rate control ---- */

static gsize encode_size(const char *codec, const char *props, gboolean set_in_ready, guint bitrate,
                         gboolean hevc, gboolean decode)
{
    gchar *src = src_desc(30, "snow", 320, 240);
    gchar *desc = g_strdup_printf("%s ! %s name=enc hw-encode=false %s ! appsink name=out "
                                  "sync=false",
                                  src, codec, props);
    GstElement *pipe = build(desc);
    g_free(desc);
    g_free(src);
    if (!pipe)
        return 0;
    GstElement *enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    if (set_in_ready) {
        /* Built (READY) elements must take a new bitrate before streaming. */
        CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    }
    g_object_set(enc, "bitrate", bitrate, NULL);
    gst_object_unref(enc);
    Stream s;
    stream_init(&s);
    CHECK(run_collect(pipe, &s), "rate encode");
    gsize bytes = stream_bytes(&s);
    if (decode)
        check_decodes(&s, hevc, 30, 320, 240, "rate decode");
    stream_clear(&s);
    gst_object_unref(pipe);
    return bytes;
}

/* bitrate is in bit/s: one second of incompressible input lands near the target, and an eight
 * times higher target produces a much larger stream. Applies whether set before or after the
 * element reached READY. */
static void test_bitrate_is_bits_per_second(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        const char *codec = hevc ? "nvv4l2h265enc" : "nvv4l2h264enc";
        gsize low = encode_size(codec, "", FALSE, 1000000, hevc, TRUE);
        gsize high = encode_size(codec, "", TRUE, 8000000, hevc, FALSE);
        fprintf(stderr, "%s: 1 Mbit/s -> %zu bytes, 8 Mbit/s -> %zu bytes\n", codec, low, high);
        CHECK(low > 0 && low * 8 < 1000000 * 2, "1 Mbit/s for 1 s stays near target");
        CHECK(high > low * 4, "8x bitrate yields a much larger stream");
        CHECK(high * 8 < 8000000 * 2, "8 Mbit/s for 1 s stays near target");
        /* Sub-kbit/s targets are valid property values and still encode. */
        gsize tiny = encode_size(codec, "", FALSE, 500, hevc, TRUE);
        CHECK(tiny > 0 && tiny < low, "500 bit/s encodes and is smaller than 1 Mbit/s");
    }
}

/* control-rate=constantQP: frames are coded at the constqp QP regardless of bitrate. */
static void test_constant_qp_mode(void)
{
    /* H.264: parse SliceQPY of every P slice (Baseline: CAVLC, no weighted prediction). */
    gchar *src = src_desc(10, "snow", 320, 240);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=0 control-rate=2 "
                                  "constqp=28:28:28 ! appsink name=out sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "cqp encode");
    Nal nal;
    H264Sps sps = {0};
    H264Pps pps = {0};
    if (first_nal_of(&s, FALSE, 7, &nal))
        parse_sps(&nal, &sps);
    if (first_nal_of(&s, FALSE, 8, &nal))
        parse_pps(&nal, &pps);
    CHECK(sps.ok && pps.ok, "cqp SPS/PPS parse");
    guint p_slices = 0, p_off = 0;
    for (guint i = 0; i < s.aus->len && sps.ok && pps.ok; i++) {
        Nal nals[64];
        guint n = split_nals(g_ptr_array_index(s.aus, i), nals, G_N_ELEMENTS(nals));
        for (guint k = 0; k < n; k++) {
            if (h264_type(&nals[k]) != 1 || slice_type(&nals[k]) != 0)
                continue;
            p_slices++;
            gint qp = slice_qp(&nals[k], &sps, &pps);
            if (qp != 28) {
                fprintf(stderr, "AU %u: P slice QP %d\n", i, qp);
                p_off++;
            }
        }
    }
    CHECK(p_slices > 0, "cqp stream has P slices");
    CHECK(p_off == 0, "every P slice is coded at constqp 28");
    check_decodes(&s, FALSE, 10, 320, 240, "cqp decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);

    /* Both codecs: in constant-QP mode, bitrate is not a rate-control target. */
    for (int hevc = 0; hevc < 2; hevc++) {
        const char *codec = hevc ? "nvv4l2h265enc" : "nvv4l2h264enc";
        const char *props = "control-rate=2 constqp=30:30:30";
        gsize low = encode_size(codec, props, FALSE, 100000, hevc, FALSE);
        gsize high = encode_size(codec, props, FALSE, 4000000, hevc, FALSE);
        fprintf(stderr, "%s cqp: bitrate 100k -> %zu bytes, 4M -> %zu bytes\n", codec, low, high);
        CHECK(low > 0 && high > 0, "cqp encodes");
        CHECK(high < low + low / 10 && low < high + high / 10,
              "constant-QP output size does not follow bitrate");
    }
}

/* constqp "I:P:B": constant QP values for I, P and B frames, in that order (DeepStream
 * Gst-nvvideo4linux2 encoder properties). H.264: every slice is coded at the QP of its type. */
static void test_constqp_sets_each_frame_type(void)
{
    gchar *src = src_desc(20, "ball", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false Profile=2 num-B-Frames=1 "
                                  "control-rate=2 constqp=24:28:32 ! appsink name=out sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "constqp I:P:B encode");
    Nal nal;
    H264Sps sps = {0};
    H264Pps pps = {0};
    if (first_nal_of(&s, FALSE, 7, &nal))
        parse_sps(&nal, &sps);
    if (first_nal_of(&s, FALSE, 8, &nal))
        parse_pps(&nal, &pps);
    CHECK(sps.ok && pps.ok, "constqp I:P:B SPS/PPS parse");
    static const gint want[3] = {28 /* P */, 32 /* B */, 24 /* I */};
    guint count[3] = {0}, off[3] = {0};
    for (guint i = 0; i < s.aus->len && sps.ok && pps.ok; i++) {
        Nal nals[64];
        guint n = split_nals(g_ptr_array_index(s.aus, i), nals, G_N_ELEMENTS(nals));
        for (guint k = 0; k < n; k++) {
            guint t = h264_type(&nals[k]);
            gint st = (t == 1 || t == 5) ? slice_type(&nals[k]) : -1;
            if (st < 0 || st > 2)
                continue;
            count[st]++;
            gint qp = slice_qp(&nals[k], &sps, &pps);
            if (qp != want[st]) {
                fprintf(stderr, "AU %u: slice type %d QP %d, want %d\n", i, st, qp, want[st]);
                off[st]++;
            }
        }
    }
    CHECK(count[2] > 0 && count[0] > 0 && count[1] > 0, "constqp stream has I, P and B slices");
    CHECK(off[2] == 0, "I slices are coded at the first constqp field");
    CHECK(off[0] == 0, "P slices are coded at the second constqp field");
    CHECK(off[1] == 0, "B slices are coded at the third constqp field");
    check_decodes(&s, FALSE, 20, 160, 128, "constqp I:P:B decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);

    /* H.265: the I field alone moves the IDR size; the P field alone moves the rest. */
    static const char *qps[4] = {"22:30:30", "40:30:30", "30:22:22", "30:40:40"};
    gsize first[4] = {0}, rest[4] = {0};
    for (guint q = 0; q < 4; q++) {
        src = src_desc(10, "snow", 320, 240);
        desc = g_strdup_printf("%s ! nvv4l2h265enc hw-encode=false control-rate=2 constqp=%s ! "
                               "appsink name=out sync=false",
                               src, qps[q]);
        stream_init(&s);
        CHECK(encode(desc, &s), "h265 constqp encode");
        for (guint i = 0; i < s.aus->len; i++) {
            gsize n = g_bytes_get_size(g_ptr_array_index(s.aus, i));
            if (i == 0)
                first[q] = n;
            else
                rest[q] += n;
        }
        fprintf(stderr, "h265 constqp=%s: first AU %zu bytes, rest %zu bytes\n", qps[q], first[q],
                rest[q]);
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
    CHECK(first[0] > first[1] * 2, "h265 constqp I field sets the IDR QP");
    CHECK(rest[0] < rest[1] + rest[1] / 10 && rest[1] < rest[0] + rest[0] / 10,
          "h265 constqp I field leaves P/B frames alone");
    CHECK(rest[2] > rest[3] * 2, "h265 constqp P field sets the P/B QP");
    CHECK(first[2] < first[3] + first[3] / 10 && first[3] < first[2] + first[2] / 10,
          "h265 constqp P field leaves the IDR alone");
}

/* preset-level: every documented value encodes a valid stream. */
static void test_preset_levels_encode(void)
{
    for (int level = 0; level <= 4; level++) {
        gchar *src = src_desc(4, "smpte", 160, 128);
        gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=false preset-level=%d ! "
                                      "appsink name=out sync=false",
                                      src, level);
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "preset-level encode");
        check_decodes(&s, FALSE, 4, 160, 128, "preset-level decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* Properties changed while READY (element built) are honoured by the next stream. */
static void test_props_changed_in_ready(void)
{
    gchar *src = src_desc(12, "smpte", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc name=enc hw-encode=false ! appsink name=out "
                                  "sync=false",
                                  src);
    GstElement *pipe = build(desc);
    g_free(desc);
    g_free(src);
    if (!pipe)
        return;
    GstElement *enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    g_object_set(enc, "iframeinterval", 30u, "idrinterval", 4u, "insert-aud", TRUE,
                 "insert-sps-pps", TRUE, "disable-cabac", TRUE, "Profile", 4, "num-B-Frames", 0u,
                 "preset-level", 2, "control-rate", 0, NULL);
    gst_object_unref(enc);
    Stream s;
    stream_init(&s);
    CHECK(run_collect(pipe, &s), "READY-change encode");
    check_gaps(&s, FALSE, au_is_idr, 4, "idrinterval set in READY");
    for (guint i = 0; i < s.aus->len; i++)
        CHECK(find_nal(g_ptr_array_index(s.aus, i), FALSE, 9) == 0, "AUD set in READY");
    Nal nal;
    H264Sps sps = {0};
    H264Pps pps = {0};
    if (first_nal_of(&s, FALSE, 7, &nal))
        parse_sps(&nal, &sps);
    if (first_nal_of(&s, FALSE, 8, &nal))
        parse_pps(&nal, &pps);
    CHECK(sps.profile_idc == 100, "Profile=High set in READY");
    CHECK(pps.ok && pps.entropy_coding_mode == 0, "disable-cabac set in READY");
    check_decodes(&s, FALSE, 12, 160, 128, "READY-change decode");
    stream_clear(&s);
    gst_object_unref(pipe);
}

/* An element can be taken back to NULL and run again (GStreamer state contract). */
static void test_restart_after_null(void)
{
    gchar *src = src_desc(5, "smpte", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h265enc hw-encode=false ! appsink name=out "
                                  "sync=false",
                                  src);
    GstElement *pipe = build(desc);
    g_free(desc);
    g_free(src);
    if (!pipe)
        return;
    for (int round = 0; round < 2; round++) {
        Stream s;
        stream_init(&s);
        CHECK(run_collect(pipe, &s), "restart encode");
        CHECK(s.aus->len == 5, "restart: every frame encoded");
        check_decodes(&s, TRUE, 5, 160, 128, "restart decode");
        stream_clear(&s);
    }
    gst_object_unref(pipe);
}

/* With the DeepStream plugin set installed (nvvideoconvert registered), system-memory input
 * still encodes. memory:NVMM input needs a GPU-backed nvvideoconvert and is covered by the VA
 * test on AMD hardware. */
static void test_encode_with_nvvideoconvert_installed(const char *plugin_path)
{
    GError *err = NULL;
    GstPlugin *plugin = plugin_path ? gst_plugin_load_file(plugin_path, &err) : NULL;
    if (!plugin) {
        fprintf(stderr, "FAIL load nvvideoconvert plugin %s: %s\n", plugin_path ? plugin_path : "",
                err ? err->message : "no path given");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(plugin);
    for (int hevc = 0; hevc < 2; hevc++) {
        gchar *src = src_desc(5, "smpte", 320, 240);
        gchar *desc = g_strdup_printf("%s ! %s hw-encode=false ! appsink name=out sync=false", src,
                                      hevc ? "nvv4l2h265enc" : "nvv4l2h264enc");
        Stream s;
        stream_init(&s);
        CHECK(encode(desc, &s), "encode with nvvideoconvert installed");
        CHECK(s.aus->len == 5, "nvvideoconvert installed: one AU per frame");
        check_decodes(&s, hevc, 5, 320, 240, "nvvideoconvert installed decode");
        stream_clear(&s);
        g_free(desc);
        g_free(src);
    }
}

/* hw-encode=true with a DRM device that has no VA encoder still produces a stream. */
static void test_hw_encode_without_va_device(void)
{
    g_setenv("MAINSTREAM_DRM_DEVICE", "/dev/dri/renderD250-not-present", TRUE);
    gchar *src = src_desc(4, "smpte", 160, 128);
    gchar *desc = g_strdup_printf("%s ! nvv4l2h264enc hw-encode=true ! appsink name=out "
                                  "sync=false",
                                  src);
    Stream s;
    stream_init(&s);
    CHECK(encode(desc, &s), "hw-encode without VA encodes");
    check_decodes(&s, FALSE, 4, 160, 128, "hw-encode fallback decode");
    stream_clear(&s);
    g_free(desc);
    g_free(src);
    g_unsetenv("MAINSTREAM_DRM_DEVICE");
}

/* GObject contract: every documented property reads back what was written. */
static void test_all_properties_roundtrip(void)
{
    GstElement *e = gst_element_factory_make("nvv4l2h265enc", NULL);
    CHECK(e != NULL, "h265enc");
    if (!e)
        return;
    g_object_set(e, "aq", 7u, "bit-packetization", TRUE, "capture-io-mode", 2, "constqp",
                 "20:22:24", "copy-meta", TRUE, "copy-timestamp", TRUE, "cq", 17, "enable-lossless",
                 TRUE, "EnableMVBufferMeta", TRUE, "EnableTwopassCBR", TRUE, "extended-colorformat",
                 TRUE, "force-idr", TRUE, "force-intra", TRUE, "initqp", "10:11:12", "insert-vui",
                 TRUE, "intra-refresh", "0,60,0", "maxbitrate", 9000000u, "maxperf-enable", TRUE,
                 "MeasureEncoderLatency", TRUE, "num-Ref-Frames", 3u, "output-io-mode", 5,
                 "peak-bitrate", 8000000u, "poc-type", 2u, "preset-id", 4u, "quant-b-frames", 33u,
                 "quant-i-frames", 21u, "quant-p-frames", 27u, "ratecontrol-enable", FALSE,
                 "slice-header-spacing", (guint64)1234, "SliceIntraRefreshInterval", 60u,
                 "temporalaq", TRUE, "tuning-info-id", 3, "vbvbufsize", 1000u, "vbvinit", 500u,
                 "vbv-size", 77u, "idrinterval", 90u, "num-B-Frames", 2u, "preset-level", 4,
                 "disable-cabac", TRUE, "insert-aud", TRUE, NULL);
    guint aq, maxbr, nref, peak, poc, pid, qb, qi, qp, sirf, vbuf, vinit, vsize, idr, nb;
    gint cio, cq, oio, tune, preset;
    gboolean bp, cm, ct, ll, mv, tp, ec, fidr, fintra, vui, mp, lat, rc, taq, cabac, aud;
    guint64 shs;
    gchar *cqp = NULL, *iqp = NULL, *ir = NULL;
    g_object_get(e, "aq", &aq, "bit-packetization", &bp, "capture-io-mode", &cio, "constqp", &cqp,
                 "copy-meta", &cm, "copy-timestamp", &ct, "cq", &cq, "enable-lossless", &ll,
                 "EnableMVBufferMeta", &mv, "EnableTwopassCBR", &tp, "extended-colorformat", &ec,
                 "force-idr", &fidr, "force-intra", &fintra, "initqp", &iqp, "insert-vui", &vui,
                 "intra-refresh", &ir, "maxbitrate", &maxbr, "maxperf-enable", &mp,
                 "MeasureEncoderLatency", &lat, "num-Ref-Frames", &nref, "output-io-mode", &oio,
                 "peak-bitrate", &peak, "poc-type", &poc, "preset-id", &pid, "quant-b-frames", &qb,
                 "quant-i-frames", &qi, "quant-p-frames", &qp, "ratecontrol-enable", &rc,
                 "slice-header-spacing", &shs, "SliceIntraRefreshInterval", &sirf, "temporalaq",
                 &taq, "tuning-info-id", &tune, "vbvbufsize", &vbuf, "vbvinit", &vinit, "vbv-size",
                 &vsize, "idrinterval", &idr, "num-B-Frames", &nb, "preset-level", &preset,
                 "disable-cabac", &cabac, "insert-aud", &aud, NULL);
    CHECK(aq == 7 && bp && cio == 2 && g_strcmp0(cqp, "20:22:24") == 0 && cm && ct && cq == 17,
          "roundtrip group 1");
    CHECK(ll && mv && tp && ec && fidr && fintra && g_strcmp0(iqp, "10:11:12") == 0 && vui,
          "roundtrip group 2");
    CHECK(g_strcmp0(ir, "0,60,0") == 0 && maxbr == 9000000 && mp && lat && nref == 3 && oio == 5,
          "roundtrip group 3");
    CHECK(peak == 8000000 && poc == 2 && pid == 4 && qb == 33 && qi == 21 && qp == 27 && !rc,
          "roundtrip group 4");
    CHECK(shs == 1234 && sirf == 60 && taq && tune == 3 && vbuf == 1000 && vinit == 500 &&
              vsize == 77,
          "roundtrip group 5");
    CHECK(idr == 90 && nb == 2 && preset == 4 && cabac && aud, "roundtrip group 6");
    g_free(cqp);
    g_free(iqp);
    g_free(ir);
    /* Strings replace (and free) earlier values. */
    g_object_set(e, "constqp", "30:30:30", "initqp", NULL, NULL);
    g_object_get(e, "constqp", &cqp, "initqp", &iqp, NULL);
    CHECK(g_strcmp0(cqp, "30:30:30") == 0 && iqp == NULL, "string properties replace");
    g_free(cqp);
    g_free(iqp);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_v4l2_enc_register(NULL), "register");
    test_all_properties_roundtrip();
    if (!have_factory("x264enc") || !have_factory("x265enc") || !have_factory("avdec_h264") ||
        !have_factory("avdec_h265") || !have_factory("h264parse") || !have_factory("h265parse")) {
        printf("SKIP nvv4l2enc_stream: needs x264enc, x265enc, h26{4,5}parse, avdec_h26{4,5}\n");
        return g_fail ? 1 : 0;
    }
    test_h264_encodes_decodable_stream();
    test_h265_encodes_decodable_stream();
    test_h26x_follows_downstream_caps();
    test_h26x_follows_caps_linked_after_ready();
    test_iframeinterval_places_keyframes();
    test_idrinterval_places_idrs();
    test_insert_sps_pps_before_each_idr();
    test_insert_aud_starts_each_au();
    test_h264_profile_in_sps();
    test_disable_cabac_selects_cavlc();
    test_num_b_frames_emits_b_slices();
    test_force_key_unit_mid_stream();
    test_bitrate_is_bits_per_second();
    test_constant_qp_mode();
    test_constqp_sets_each_frame_type();
    test_preset_levels_encode();
    test_props_changed_in_ready();
    test_restart_after_null();
    test_hw_encode_without_va_device();
    test_encode_with_nvvideoconvert_installed(argc > 1 ? argv[1] : NULL);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_stream: all checks passed\n");
    return 0;
}
