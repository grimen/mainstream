/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvreplay — DS 9.1 MOT-label replay transform (issue #342, PARITY §4).
 *
 * Contract: the Apache-2.0 plugin source in tree
 * (src/gst-plugins/gst-nvreplay), its call site deepstream_replay_bin.c and
 * the public DS_plugin_gst-nvreplay page. In place, passthrough
 * GstBaseTransform that stands in for the PGIE. On start it loads one MOT
 * detection file per stream (label-dir + file name); per batch it attaches
 * the boxes of frame (frame_num % max_frame_nums[pad_index]) as
 * NvDsObjectMeta, scaled from label space to the frame size, and sets
 * bInferDone.
 *
 * Portable differences from the CUDA build:
 *   - Frame size comes from the negotiated caps (the mux output
 *     resolution, which is what NvBufSurface surfaceList[i].width/height
 *     hold after nvstreammux), else from frame meta pipeline size. System
 *     memory caps are accepted as well as memory:NVMM.
 *   - The expected stream count is the number of label files. DS asks
 *     upstream through the gst-nvquery batch-size query, which lives in a
 *     closed library that our mux does not answer. Frames whose pad_index
 *     has no label file are skipped, as DS does.
 *   - Inputs DS does not guard (unset label-dir, non-numeric fields,
 *     max-frame-nums 0 or past the end of the file) post an error or
 *     produce an empty frame. They do not crash.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvreplay.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"

GST_DEBUG_CATEGORY_STATIC(gst_nv_replay_debug);
#define GST_CAT_DEFAULT gst_nv_replay_debug

/* gstnvreplay.cpp defaults */
#define DEFAULT_UNIQUE_ID 15
#define DEFAULT_LABEL_WIDTH 1920
#define DEFAULT_LABEL_HEIGHT 1080
#define DEFAULT_INTERVAL 1
#define MAX_INTERVAL 32
#define LABEL_CLASS 1
#define LABEL_NAME "Person"
#define MAX_LABEL_FRAMES INT_MAX

#define REPLAY_CAPS                                                                                \
    GST_VIDEO_CAPS_MAKE_WITH_FEATURES("memory:NVMM", "{ NV12, RGBA, I420 }")                       \
    ";" GST_VIDEO_CAPS_MAKE("{ NV12, RGBA, I420 }")

enum {
    PROP_0,
    PROP_LABEL_DIR,
    PROP_FILE_NAMES,
    PROP_MAX_FRAME_NUMS,
    PROP_LABEL_WIDTH,
    PROP_LABEL_HEIGHT,
    PROP_INTERVAL,
};

typedef struct {
    gfloat left, top, width, height, confidence;
} ReplayBox;

typedef struct {
    /* frames[i] is a GArray of ReplayBox for label frame i + 1 */
    GPtrArray *frames;
    guint64 max_frame_num;
} ReplayStream;

typedef struct _GstNvReplay {
    GstBaseTransform parent;

    gchar *label_dir;
    gchar *file_names;
    gchar *max_frame_nums_str;
    guint label_width;
    guint label_height;
    guint interval;

    guint interval_counter;
    GArray *streams; /* ReplayStream, one per label file, pad_index order */
    GstVideoInfo info;
    gboolean have_info;
    gboolean warned_batch;
} GstNvReplay;

typedef struct _GstNvReplayClass {
    GstBaseTransformClass parent_class;
} GstNvReplayClass;

#define GST_TYPE_NV_REPLAY (gst_nv_replay_get_type())
#define GST_NV_REPLAY(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_REPLAY, GstNvReplay))

G_DEFINE_TYPE(GstNvReplay, gst_nv_replay, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(REPLAY_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(REPLAY_CAPS));

/* ---- label files -------------------------------------------------------- */

static void stream_clear(gpointer data)
{
    ReplayStream *s = data;
    if (s->frames)
        g_ptr_array_unref(s->frames);
    s->frames = NULL;
}

static void free_box_array(gpointer data)
{
    g_array_unref(data);
}

static void clear_streams(GstNvReplay *self)
{
    if (self->streams)
        g_array_set_size(self->streams, 0);
}

/* std::stoi: optional leading space and sign, then at least one digit. */
static gboolean parse_leading_int(const gchar *tok, gint64 *out)
{
    gchar *end = NULL;
    gint64 v;

    errno = 0;
    v = g_ascii_strtoll(tok, &end, 10);
    if (end == tok || errno == ERANGE)
        return FALSE;
    *out = v;
    return TRUE;
}

/* std::stof: leading float, trailing text ignored. */
static gboolean parse_leading_float(const gchar *tok, gfloat *out)
{
    gchar *end = NULL;
    gdouble v = g_ascii_strtod(tok, &end);

    if (end == tok)
        return FALSE;
    *out = (gfloat)v;
    return TRUE;
}

static gboolean blank(const gchar *s)
{
    for (; *s; s++)
        if (!g_ascii_isspace(*s))
            return FALSE;
    return TRUE;
}

/* One MOT file: frame(1-based),id,left,top,width,height,confidence[,...].
 * Tokens 2..6 make a box; a line with fewer tokens adds no box but still
 * extends the frame list up to its frame number. */
static gboolean load_stream(GstNvReplay *self, const gchar *path, ReplayStream *out)
{
    gchar *text = NULL;
    GError *err = NULL;
    gchar **lines;
    gboolean ok = TRUE;

    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvreplay: label path %s does not exist", path),
                          (NULL));
        return FALSE;
    }
    if (!g_file_get_contents(path, &text, NULL, &err)) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvreplay: cannot read label file %s", path),
                          ("%s", err ? err->message : "?"));
        g_clear_error(&err);
        return FALSE;
    }

    out->frames = g_ptr_array_new_with_free_func(free_box_array);
    lines = g_strsplit(text, "\n", -1);
    for (guint li = 0; ok && lines[li]; li++) {
        gchar **tok;
        ReplayBox box;
        gfloat vals[5];
        guint nvals = 0;
        gint64 frame = 0;
        guint nt;

        if (blank(lines[li]))
            continue;
        tok = g_strsplit(lines[li], ",", -1);
        nt = g_strv_length(tok);
        if (!parse_leading_int(tok[0], &frame) || frame < 1 || frame > MAX_LABEL_FRAMES) {
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED,
                ("nvreplay: frame number should be in range [1, %d]", MAX_LABEL_FRAMES),
                ("%s line %u: '%s'", path, li + 1, lines[li]));
            ok = FALSE;
        }
        while (ok && out->frames->len < (guint)frame)
            g_ptr_array_add(out->frames, g_array_new(FALSE, FALSE, sizeof(ReplayBox)));
        for (guint i = 2; ok && i <= 6 && i < nt; i++) {
            if (!parse_leading_float(tok[i], &vals[nvals])) {
                GST_ELEMENT_ERROR(self, STREAM, FAILED,
                                  ("nvreplay: invalid number in label file %s", path),
                                  ("line %u field %u: '%s'", li + 1, i + 1, tok[i]));
                ok = FALSE;
                break;
            }
            nvals++;
        }
        if (ok && nvals == 5) {
            box.left = vals[0];
            box.top = vals[1];
            box.width = vals[2];
            box.height = vals[3];
            box.confidence = vals[4];
            g_array_append_val(g_ptr_array_index(out->frames, frame - 1), box);
        }
        g_strfreev(tok);
    }
    g_strfreev(lines);
    g_free(text);
    /* default max frame: the highest frame number in the file */
    out->max_frame_num = out->frames->len;
    return ok;
}

static gboolean load_replay_data(GstNvReplay *self)
{
    gchar **names;
    guint n;
    gboolean ok = TRUE;

    clear_streams(self);
    if (!self->label_dir || !self->file_names) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvreplay: label-dir and file-names are required"),
                          (NULL));
        return FALSE;
    }

    names = g_strsplit(self->file_names, ";", -1);
    n = g_strv_length(names);
    /* getline(';') yields no trailing empty entry for "a;b;" */
    if (n > 0 && names[n - 1][0] == '\0')
        n--;
    for (guint i = 0; ok && i < n; i++) {
        /* label-dir and file name are concatenated, as in DS (README uses a
         * trailing '/' on label-dir). */
        gchar *path = g_strconcat(self->label_dir, names[i], NULL);
        ReplayStream s = {NULL, 0};
        ok = load_stream(self, path, &s);
        g_array_append_val(self->streams, s);
        g_free(path);
    }
    g_strfreev(names);
    if (!ok) {
        clear_streams(self);
        return FALSE;
    }
    if (self->streams->len == 0) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvreplay: file-names lists no label file"),
                          (NULL));
        return FALSE;
    }

    if (self->max_frame_nums_str) {
        gchar **mf = g_strsplit(self->max_frame_nums_str, ";", -1);
        for (guint i = 0; mf[i] && i < self->streams->len; i++) {
            guint64 v;
            gchar *end = NULL;
            if (mf[i][0] == '\0')
                continue; /* empty entry keeps the file default */
            v = g_ascii_strtoull(mf[i], &end, 10);
            if (end == mf[i]) {
                GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvreplay: invalid max-frame-nums entry"),
                                  ("entry %u: '%s'", i, mf[i]));
                g_strfreev(mf);
                clear_streams(self);
                return FALSE;
            }
            g_array_index(self->streams, ReplayStream, i).max_frame_num = v;
        }
        g_strfreev(mf);
    }
    GST_INFO_OBJECT(self, "read %u label files", self->streams->len);
    return TRUE;
}

/* ---- per batch ---------------------------------------------------------- */

static void attach_frame(GstNvReplay *self, NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                         GArray *boxes, gfloat sx, gfloat sy)
{
    static gchar font_name[] = "Serif";

    (void)self;
    for (guint i = 0; boxes && i < boxes->len; i++) {
        const ReplayBox *b = &g_array_index(boxes, ReplayBox, i);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        NvOSD_RectParams *r;
        NvOSD_TextParams *t;
        gfloat ty;

        if (!obj)
            break;
        r = &obj->rect_params;
        t = &obj->text_params;
        r->left = b->left * sx;
        r->top = b->top * sy;
        r->width = b->width * sx;
        r->height = b->height * sy;
        r->has_bg_color = 0;
        r->bg_color = (NvOSD_ColorParams){1, 1, 0, 0.4};
        r->border_width = 3;
        r->border_color = (NvOSD_ColorParams){1, 0, 0, 1};

        obj->unique_component_id = DEFAULT_UNIQUE_ID;
        obj->confidence = b->confidence;
        obj->object_id = UNTRACKED_OBJECT_ID;
        obj->class_id = LABEL_CLASS;
        g_strlcpy(obj->obj_label, LABEL_NAME, MAX_LABEL_SIZE);

        t->display_text = g_strdup(LABEL_NAME);
        /* offsets are unsigned: clamp instead of wrapping near the edge */
        t->x_offset = r->left > 0 ? (unsigned int)r->left : 0;
        ty = r->top - 10;
        t->y_offset = ty > 0 ? (unsigned int)ty : 0;
        t->set_bg_clr = 1;
        t->text_bg_clr = (NvOSD_ColorParams){0, 0, 0, 1};
        t->font_params.font_name = font_name;
        t->font_params.font_size = 11;
        t->font_params.font_color = (NvOSD_ColorParams){1, 1, 1, 1};

        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    frame->bInferDone = TRUE;
}

static void frame_size(GstNvReplay *self, const NvDsFrameMeta *f, guint *w, guint *h)
{
    *w = self->have_info ? (guint)GST_VIDEO_INFO_WIDTH(&self->info) : 0;
    *h = self->have_info ? (guint)GST_VIDEO_INFO_HEIGHT(&self->info) : 0;
    if (!*w || !*h) {
        *w = f->pipeline_width ? f->pipeline_width : f->source_frame_width;
        *h = f->pipeline_height ? f->pipeline_height : f->source_frame_height;
    }
}

static GstFlowReturn gst_nv_replay_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvReplay *self = GST_NV_REPLAY(base);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    guint n_streams = self->streams ? self->streams->len : 0;

    if (!batch) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("NvDsBatchMeta not found for input buffer."),
                          (NULL));
        return GST_FLOW_ERROR;
    }
    if (!self->warned_batch && batch->max_frames_in_batch > n_streams) {
        GST_WARNING_OBJECT(self, "batch holds up to %u frames but only %u label files are set",
                           batch->max_frames_in_batch, n_streams);
        self->warned_batch = TRUE;
    }

    if (self->interval_counter == 0) {
        nvds_acquire_meta_lock(batch);
        for (NvDsMetaList *l = batch->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *f = l->data;
            ReplayStream *s;
            GArray *boxes = NULL;
            guint w, h;
            gfloat sx, sy;

            if (f->pad_index >= n_streams) {
                GST_ERROR_OBJECT(self, "label files do not cover stream %u", f->pad_index);
                continue;
            }
            s = &g_array_index(self->streams, ReplayStream, f->pad_index);
            if (s->max_frame_num > 0) {
                guint64 idx = (guint64)f->frame_num % s->max_frame_num;
                if (idx < s->frames->len)
                    boxes = g_ptr_array_index(s->frames, idx);
            }
            frame_size(self, f, &w, &h);
            sx = self->label_width ? (gfloat)w / (gfloat)self->label_width : 1.0f;
            sy = self->label_height ? (gfloat)h / (gfloat)self->label_height : 1.0f;
            attach_frame(self, batch, f, boxes, sx, sy);
        }
        nvds_release_meta_lock(batch);
    }
    self->interval_counter = (self->interval_counter + 1) % (self->interval + 1);
    return GST_FLOW_OK;
}

/* ---- GstBaseTransform --------------------------------------------------- */

static gboolean gst_nv_replay_start(GstBaseTransform *base)
{
    GstNvReplay *self = GST_NV_REPLAY(base);

    self->interval_counter = 0;
    self->have_info = FALSE;
    self->warned_batch = FALSE;
    return load_replay_data(self);
}

static gboolean gst_nv_replay_stop(GstBaseTransform *base)
{
    clear_streams(GST_NV_REPLAY(base));
    return TRUE;
}

static gboolean gst_nv_replay_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvReplay *self = GST_NV_REPLAY(base);

    (void)outcaps;
    self->have_info = gst_video_info_from_caps(&self->info, incaps);
    return TRUE;
}

/* ---- GObject ------------------------------------------------------------ */

static void gst_nv_replay_set_property(GObject *obj, guint prop_id, const GValue *value,
                                       GParamSpec *pspec)
{
    GstNvReplay *self = GST_NV_REPLAY(obj);

    switch (prop_id) {
        case PROP_LABEL_DIR:
            g_free(self->label_dir);
            self->label_dir = g_value_dup_string(value);
            break;
        case PROP_FILE_NAMES:
            g_free(self->file_names);
            self->file_names = g_value_dup_string(value);
            break;
        case PROP_MAX_FRAME_NUMS:
            g_free(self->max_frame_nums_str);
            self->max_frame_nums_str = g_value_dup_string(value);
            break;
        case PROP_LABEL_WIDTH:
            self->label_width = g_value_get_uint(value);
            break;
        case PROP_LABEL_HEIGHT:
            self->label_height = g_value_get_uint(value);
            break;
        case PROP_INTERVAL:
            self->interval = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_replay_get_property(GObject *obj, guint prop_id, GValue *value,
                                       GParamSpec *pspec)
{
    GstNvReplay *self = GST_NV_REPLAY(obj);

    switch (prop_id) {
        case PROP_LABEL_DIR:
            g_value_set_string(value, self->label_dir);
            break;
        case PROP_FILE_NAMES:
            g_value_set_string(value, self->file_names);
            break;
        case PROP_MAX_FRAME_NUMS:
            g_value_set_string(value, self->max_frame_nums_str);
            break;
        case PROP_LABEL_WIDTH:
            g_value_set_uint(value, self->label_width);
            break;
        case PROP_LABEL_HEIGHT:
            g_value_set_uint(value, self->label_height);
            break;
        case PROP_INTERVAL:
            g_value_set_uint(value, self->interval);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_replay_finalize(GObject *obj)
{
    GstNvReplay *self = GST_NV_REPLAY(obj);

    g_free(self->label_dir);
    g_free(self->file_names);
    g_free(self->max_frame_nums_str);
    if (self->streams)
        g_array_unref(self->streams);
    G_OBJECT_CLASS(gst_nv_replay_parent_class)->finalize(obj);
}

static void gst_nv_replay_class_init(GstNvReplayClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);
    const GParamFlags rw = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS;

    GST_DEBUG_CATEGORY_INIT(gst_nv_replay_debug, "nvreplay", 0, "nvreplay");

    gobject_class->set_property = gst_nv_replay_set_property;
    gobject_class->get_property = gst_nv_replay_get_property;
    gobject_class->finalize = gst_nv_replay_finalize;

    trans_class->start = GST_DEBUG_FUNCPTR(gst_nv_replay_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_nv_replay_stop);
    trans_class->set_caps = GST_DEBUG_FUNCPTR(gst_nv_replay_set_caps);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nv_replay_transform_ip);

    g_object_class_install_property(
        gobject_class, PROP_LABEL_DIR,
        g_param_spec_string("label-dir", "Object ground truth label directory",
                            "Object ground truth label directory", NULL, rw));
    g_object_class_install_property(
        gobject_class, PROP_FILE_NAMES,
        g_param_spec_string("file-names", "Object ground truth file names",
                            "Object ground truth file names", NULL, rw));
    g_object_class_install_property(
        gobject_class, PROP_MAX_FRAME_NUMS,
        g_param_spec_string("max-frame-nums", "Maximum number of frames for each stream",
                            "Maximum number of frames for each stream", NULL, rw));
    g_object_class_install_property(
        gobject_class, PROP_LABEL_WIDTH,
        g_param_spec_uint("label-width", "Label width",
                          "Frame width in the scale of ground truth labels", 0, G_MAXUINT,
                          DEFAULT_LABEL_WIDTH, rw | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_LABEL_HEIGHT,
        g_param_spec_uint("label-height", "Label height",
                          "Frame height in the scale of ground truth labels", 0, G_MAXUINT,
                          DEFAULT_LABEL_HEIGHT, rw | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("interval", "Load label interval",
                          "Number of consecutive batches to be skipped for adding label to meta", 0,
                          MAX_INTERVAL, DEFAULT_INTERVAL, rw | GST_PARAM_MUTABLE_READY));

    gst_element_class_add_static_pad_template(element_class, &src_template);
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_set_static_metadata(
        element_class, "NvReplay plugin", "NvReplay Plugin",
        "Replay MOT-format detection labels as object metadata (stands in for the PGIE)",
        "mainstream contributors");
}

static void gst_nv_replay_init(GstNvReplay *self)
{
    GstBaseTransform *base = GST_BASE_TRANSFORM(self);

    /* Only metadata is added; the buffer passes through untouched. */
    gst_base_transform_set_in_place(base, TRUE);
    gst_base_transform_set_passthrough(base, TRUE);

    self->label_width = DEFAULT_LABEL_WIDTH;
    self->label_height = DEFAULT_LABEL_HEIGHT;
    self->interval = DEFAULT_INTERVAL;
    self->streams = g_array_new(FALSE, TRUE, sizeof(ReplayStream));
    g_array_set_clear_func(self->streams, stream_clear);
}

gboolean gst_nv_replay_register(GstPlugin *plugin)
{
    if (!gst_element_register(plugin, "nvreplay", GST_RANK_PRIMARY, GST_TYPE_NV_REPLAY))
        return FALSE;
    return gst_nv_replay_src_register(plugin);
}
