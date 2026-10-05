/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Host NvBufAudio classification. Input buffers and audio frame metadata are
 * produced by nvstreammux; this transform does not rewrite audio samples. */
#include "gstnvinferaudio.h"
#include "audio_mel.h"
#include "audio_window.h"
#include "audio_classifier_meta.h"
#include "nvinfer_cfg.h"
#include "nvinferserver_ort.h"
#include "provider.h"
#include "gstnvdsmeta.h"
#include "nvds_audio_meta.h"
#include <dlfcn.h>
#include <math.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvinferaudio_debug);
#undef GST_CAT_DEFAULT
#define GST_CAT_DEFAULT gst_nvinferaudio_debug

struct _GstNvInferAudio {
    GstBaseTransform parent;
    NvInferCfg cfg;
    gchar *config_path;
    GstStructure *audio_transform;
    AudioMelConfig mel;
    guint audio_framesize, audio_hopsize, unique_id, batch_size;
    gboolean batch_size_set, unique_id_set, logged_compile;
    GHashTable *windows;
    NvInferServerOrt *ort;
    ProviderCtx *provider;
    ProviderProgram *program;
};
G_DEFINE_TYPE(GstNvInferAudio, gst_nvinferaudio, GST_TYPE_BASE_TRANSFORM)
enum {
    PROP_0,
    PROP_CONFIG,
    PROP_UNIQUE_ID,
    PROP_BATCH_SIZE,
    PROP_AUDIO_TRANSFORM,
    PROP_AUDIO_FRAMESIZE,
    PROP_AUDIO_HOPSIZE
};
static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("audio/x-raw(memory:NVMM)"));
static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("audio/x-raw(memory:NVMM)"));
static void set_property(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(o);
    switch (id) {
        case PROP_CONFIG:
            g_free(s->config_path);
            s->config_path = g_value_dup_string(v);
            break;
        case PROP_UNIQUE_ID:
            s->unique_id = g_value_get_uint(v);
            s->unique_id_set = TRUE;
            break;
        case PROP_BATCH_SIZE:
            s->batch_size = g_value_get_uint(v);
            s->batch_size_set = TRUE;
            break;
        case PROP_AUDIO_TRANSFORM:
            if (s->audio_transform)
                gst_structure_free(s->audio_transform);
            s->audio_transform = g_value_dup_boxed(v);
            break;
        case PROP_AUDIO_FRAMESIZE:
            s->audio_framesize = g_value_get_uint(v);
            break;
        case PROP_AUDIO_HOPSIZE:
            s->audio_hopsize = g_value_get_uint(v);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
    }
}
static void get_property(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(o);
    switch (id) {
        case PROP_CONFIG:
            g_value_set_string(v, s->config_path);
            break;
        case PROP_UNIQUE_ID:
            g_value_set_uint(v, s->unique_id);
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(v, s->batch_size);
            break;
        case PROP_AUDIO_TRANSFORM:
            g_value_set_boxed(v, s->audio_transform);
            break;
        case PROP_AUDIO_FRAMESIZE:
            g_value_set_uint(v, s->audio_framesize);
            break;
        case PROP_AUDIO_HOPSIZE:
            g_value_set_uint(v, s->audio_hopsize);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
    }
}
static gboolean start(GstBaseTransform *t)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(t);
    GError *err = NULL;
    if (!s->config_path || !nvinfer_cfg_parse_ini(&s->cfg, s->config_path, &err)) {
        GST_ELEMENT_ERROR(s, RESOURCE, SETTINGS, ("nvinferaudio config could not be read"),
                          ("%s", err ? err->message : "config-file-path is required"));
        g_clear_error(&err);
        return FALSE;
    }
    /* SONYC's classifier threshold is in [class-attrs-all], not the
     * classifier-threshold property key used by nvinfer. */
    GKeyFile *ini = g_key_file_new();
    if (g_key_file_load_from_file(ini, s->config_path, G_KEY_FILE_NONE, NULL) &&
        g_key_file_has_key(ini, "class-attrs-all", "threshold", NULL)) {
        gdouble threshold = g_key_file_get_double(ini, "class-attrs-all", "threshold", NULL);
        if (isfinite(threshold) && threshold >= 0 && threshold <= 1)
            s->cfg.classifier_threshold = (gfloat)threshold;
    }
    g_key_file_unref(ini);
    if (s->audio_transform && !audio_mel_config_parse(&s->mel, s->audio_transform)) {
        GST_ELEMENT_ERROR(s, RESOURCE, SETTINGS, ("invalid audio-transform"),
                          ("melsdb settings invalid"));
        return FALSE;
    }
    if (!s->unique_id_set && s->cfg.unique_id)
        s->unique_id = s->cfg.unique_id;
    if (!s->batch_size_set)
        s->batch_size = s->cfg.batch_size;
    if (!s->cfg.onnx_file[0] || !g_file_test(s->cfg.onnx_file, G_FILE_TEST_IS_REGULAR)) {
        GST_ELEMENT_ERROR(s, RESOURCE, NOT_FOUND, ("ONNX audio model unavailable"),
                          ("onnx-file=%s", s->cfg.onnx_file));
        return FALSE;
    }
    s->windows = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL,
                                       (GDestroyNotify)audio_window_free);
    s->ort = nvinferserver_ort_open(s->cfg.onnx_file);
    if (s->ort) {
        /* nvinferserver_ort_open returns NULL unless the session was created
         * with the MIGraphX execution provider and CPU fallback disabled. */
        GST_INFO_OBJECT(s, "audio onnx compiled backend=ort-migraphx-ep");
        s->logged_compile = TRUE;
    } else {
        ProviderConfig pc;
        nvinfer_cfg_to_provider(&s->cfg, &pc);
        pc.cache_dir = g_getenv("MAINSTREAM_MXR_CACHE");
        if (provider_create(&pc, NV_PROV_MIGRAPHX, &s->provider) != NV_PROV_OK || !s->provider) {
            GST_ELEMENT_ERROR(s, LIBRARY, INIT, ("no audio inference provider available"),
                              ("ONNX Runtime or MIGraphX is required"));
            return FALSE;
        }
    }
    return TRUE;
}
static gboolean stop(GstBaseTransform *t)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(t);
    if (s->windows)
        g_hash_table_unref(s->windows);
    s->windows = NULL;
    nvinferserver_ort_close(s->ort);
    s->ort = NULL;
    if (s->provider)
        provider_destroy(s->provider);
    s->provider = NULL;
    s->program = NULL;
    nvinfer_cfg_clear(&s->cfg);
    nvinfer_cfg_init(&s->cfg);
    return TRUE;
}
static gboolean copy_scores(const ProviderTensor *tensor, gsize n, gfloat **out)
{
    if (!tensor->ptr || !n || n > G_MAXSIZE / sizeof(gfloat))
        return FALSE;
    *out = g_new(gfloat, n);
    if (!tensor->device) {
        memcpy(*out, tensor->ptr, n * sizeof(gfloat));
        return TRUE;
    }
    /* The MIGraphX provider stages host inputs on HIP and returns a device
     * output view. Copy it before releasing that view. Keep ORT-only builds
     * free of a link-time ROCm dependency. */
    static int (*hip_copy)(void *, const void *, size_t, int);
    static gsize looked_up = 0;
    if (g_once_init_enter(&looked_up)) {
        void *hip = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!hip)
            hip = dlopen("libamdhip64.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (hip)
            hip_copy = (int (*)(void *, const void *, size_t, int))dlsym(hip, "hipMemcpy");
        g_once_init_leave(&looked_up, 1);
    }
    if (!hip_copy || hip_copy(*out, tensor->ptr, n * sizeof(gfloat), 2) != 0) {
        g_free(*out);
        *out = NULL;
        return FALSE;
    }
    return TRUE;
}
static gboolean run_model(GstNvInferAudio *s, const gfloat *mel, guint frames, gfloat **out,
                          gsize *count)
{
    int64_t shape[4] = {1, 1, frames, s->mel.num_mels};
    if (s->ort) {
        static const char *names[] = {"input", "input.1", "input1", "data", "images", "A", NULL};
        for (guint i = 0; names[i]; ++i) {
            int64_t oshape[8];
            int32_t olen = 0;
            size_t n = 0;
            if (nvinferserver_ort_run(s->ort, mel, shape, 4, names[i], out, oshape, &olen, &n)) {
                *count = n;
                return TRUE;
            }
        }
        return FALSE;
    }
    if (s->provider) {
        ProviderTensor in = {
            .name = "input", .ptr = mel, .shape = shape, .shape_len = 4, .device = 0};
        ProviderTensor *outs = NULL;
        int32_t nout = 0;
        ProviderStatus status = provider_program_get(s->provider, shape, 4, 1, &s->program);
        if (status != NV_PROV_OK) {
            GST_WARNING_OBJECT(s, "audio model compile: %s (%s)", provider_status_string(status),
                               provider_error_string(s->provider));
            return FALSE;
        }
        if (!s->logged_compile) {
            const char *target = provider_compile_target();
            GST_INFO_OBJECT(s, "audio onnx compiled backend=libmigraphx_c target=%s",
                            (target && target[0]) ? target : "unrecorded");
            s->logged_compile = TRUE;
        }
        static const char *names[] = {"input", "input.1", "input1", "data", "A", NULL};
        gboolean ok = FALSE;
        for (guint i = 0; names[i]; ++i) {
            in.name = names[i];
            status = provider_run(s->provider, s->program, &in, 1, &outs, &nout);
            if (status == NV_PROV_OK && nout > 0) {
                gsize n = 1;
                for (int32_t d = 0; d < outs[0].shape_len; ++d) {
                    if (outs[0].shape[d] <= 0 || n > G_MAXSIZE / (gsize)outs[0].shape[d]) {
                        n = 0;
                        break;
                    }
                    n *= (gsize)outs[0].shape[d];
                }
                if (n && copy_scores(&outs[0], n, out)) {
                    *count = n;
                    ok = TRUE;
                }
                provider_outputs_release(s->provider, outs);
                break;
            }
            GST_DEBUG_OBJECT(s, "audio model input %s: %s (%s)", in.name,
                             provider_status_string(status), provider_error_string(s->provider));
        }
        if (!ok)
            GST_WARNING_OBJECT(s, "audio model run: %s (%s)", provider_status_string(status),
                               provider_error_string(s->provider));
        return ok;
    }
    return FALSE;
}
static GstFlowReturn transform_ip(GstBaseTransform *t, GstBuffer *buf)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(t);
    GstMapInfo map = GST_MAP_INFO_INIT;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch || batch->base_meta.meta_type != NVDS_AUDIO_BATCH_META ||
        !gst_buffer_map(buf, &map, GST_MAP_READ))
        return GST_FLOW_ERROR;
    if (map.size < sizeof(NvBufAudio)) {
        gst_buffer_unmap(buf, &map);
        return GST_FLOW_ERROR;
    }
    const NvBufAudio *audio = (const NvBufAudio *)map.data;
    if (audio->numFilled > audio->batchSize || audio->numFilled > s->batch_size ||
        !audio->audioBuffers || g_list_length(batch->frame_meta_list) < audio->numFilled) {
        gst_buffer_unmap(buf, &map);
        return GST_FLOW_ERROR;
    }
    GList *node = batch->frame_meta_list;
    for (guint i = 0; i < audio->numFilled; ++i, node = node->next) {
        guint frames = 0;
        const NvBufAudioParams *entry = &audio->audioBuffers[i];
        gpointer key = GUINT_TO_POINTER(entry->sourceId + 1);
        AudioWindow *window = g_hash_table_lookup(s->windows, key);
        if (!window) {
            window = audio_window_new();
            g_hash_table_insert(s->windows, key, window);
        }
        NvBufAudioParams view;
        if (!audio_window_push(window, entry, s->audio_framesize, s->audio_hopsize, &view))
            continue;
        do {
            gfloat *mel = audio_mel_transform(&view, &s->mel, &frames);
            if (!mel) {
                GST_WARNING_OBJECT(s, "unsupported or short NvBufAudio entry %u", i);
            }
            else {
                gfloat *scores = NULL;
                gsize n = 0;
                if (run_model(s, mel, frames, &scores, &n))
                    audio_classifier_attach(batch, node->data, s->unique_id,
                                            s->cfg.classifier_threshold, s->cfg.labels,
                                            s->cfg.n_labels, scores, n);
                else {
                    GST_ELEMENT_ERROR(s, STREAM, FAILED, ("audio model inference failed"),
                                      ("NvBufAudio entry %u", i));
                    g_free(scores);
                    g_free(mel);
                    gst_buffer_unmap(buf, &map);
                    return GST_FLOW_ERROR;
                }
                g_free(scores);
                g_free(mel);
            }
            audio_window_advance(window,
                                 s->audio_hopsize ? s->audio_hopsize : view.dataSize / view.bpf);
        } while (audio_window_view(window, s->audio_framesize, &view));
    }
    gst_buffer_unmap(buf, &map);
    return GST_FLOW_OK;
}
static void finalize(GObject *o)
{
    GstNvInferAudio *s = GST_NVINFERAUDIO(o);
    g_free(s->config_path);
    if (s->windows)
        g_hash_table_unref(s->windows);
    if (s->audio_transform)
        gst_structure_free(s->audio_transform);
    nvinfer_cfg_clear(&s->cfg);
    G_OBJECT_CLASS(gst_nvinferaudio_parent_class)->finalize(o);
}
static void gst_nvinferaudio_class_init(GstNvInferAudioClass *k)
{
    GObjectClass *g = G_OBJECT_CLASS(k);
    GstElementClass *e = GST_ELEMENT_CLASS(k);
    GstBaseTransformClass *b = GST_BASE_TRANSFORM_CLASS(k);
    g->set_property = set_property;
    g->get_property = get_property;
    g->finalize = finalize;
    g_object_class_install_property(g, PROP_CONFIG,
                                    g_param_spec_string("config-file-path", "Config file",
                                                        "DeepStream inference INI", NULL,
                                                        G_PARAM_READWRITE));
    g_object_class_install_property(g, PROP_UNIQUE_ID,
                                    g_param_spec_uint("unique-id", "Unique ID",
                                                      "Classifier component ID", 0, G_MAXUINT, 1,
                                                      G_PARAM_READWRITE));
    g_object_class_install_property(g, PROP_BATCH_SIZE,
                                    g_param_spec_uint("batch-size", "Batch size",
                                                      "Maximum audio batch entries", 1, G_MAXUINT,
                                                      1, G_PARAM_READWRITE));
    g_object_class_install_property(g, PROP_AUDIO_TRANSFORM,
                                    g_param_spec_boxed("audio-transform", "Audio transform",
                                                       "melsdb transform", GST_TYPE_STRUCTURE,
                                                       G_PARAM_READWRITE));
    g_object_class_install_property(g, PROP_AUDIO_FRAMESIZE,
                                    g_param_spec_uint("audio-framesize", "Audio frame size",
                                                      "Audio samples per inference frame", 0,
                                                      G_MAXUINT, 0, G_PARAM_READWRITE));
    g_object_class_install_property(g, PROP_AUDIO_HOPSIZE,
                                    g_param_spec_uint("audio-hopsize", "Audio hop size",
                                                      "Audio samples between inference frames", 0,
                                                      G_MAXUINT, 0, G_PARAM_READWRITE));
    gst_element_class_add_static_pad_template(e, &sink_tmpl);
    gst_element_class_add_static_pad_template(e, &src_tmpl);
    GST_DEBUG_CATEGORY_INIT(gst_nvinferaudio_debug, "nvinferaudio", 0,
                            "DeepStream audio inference");
    gst_element_class_set_static_metadata(e, "DeepStream audio inference", "Filter/Audio",
                                          "Host mel and ONNX audio classifier",
                                          "mainstream contributors");
    b->start = start;
    b->stop = stop;
    b->transform_ip = transform_ip;
}
static void gst_nvinferaudio_init(GstNvInferAudio *s)
{
    nvinfer_cfg_init(&s->cfg);
    audio_mel_config_init(&s->mel);
    s->unique_id = 1;
    s->batch_size = 1;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(s), TRUE);
}
gboolean gst_nvinferaudio_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvinferaudio", GST_RANK_PRIMARY, GST_TYPE_NVINFERAUDIO);
}
