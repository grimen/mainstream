/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvtracker — clean-room GstBaseTransform matching DS 9.1 gstnvtracker.cpp
 * GObject names. Default-links nvmot_iou; ll-lib-file dlopens an alternate
 * NvMOT .so. Dummy in-place passthrough if init fails (CPU CI).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvtracker.h"

#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdstracker.h"

#include <gst/video/video.h>

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <map>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <thread>
#include <vector>

#define DEFAULT_TRACKER_WIDTH 960
#define DEFAULT_TRACKER_HEIGHT 544
#define DEFAULT_GPU_ID 0
#define DEFAULT_DISPLAY_TRACKING_ID TRUE
#define DEFAULT_INPUT_TENSOR_META FALSE
#define DEFAULT_USER_META_POOL_SIZE 32
#define DEFAULT_SUB_BATCH_ERR_RECOVERY_TRIALS 0
#define DEFAULT_TRACK_ID_RESET_MODE 1 /* TrackingIdResetMode_NewIdAfterStreamReset */
#define TRACK_ID_RESET_MODE_MAX 3

static guint64 g_mask_alloc_bytes;

extern "C" uint64_t nvtracker_mask_alloc_bytes(void)
{
    return __atomic_load_n(&g_mask_alloc_bytes, __ATOMIC_RELAXED);
}

#define FORMATS "I420, NV12, RGBA"

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

enum {
    PROP_0,
    PROP_TRACKER_WIDTH,
    PROP_TRACKER_HEIGHT,
    PROP_GPU_DEVICE_ID,
    PROP_LL_CONFIG_PATH,
    PROP_LL_LIB_PATH,
    PROP_SELECTIVE_TRACKING,
    PROP_COMPUTE_HW,
    PROP_DISPLAY_TRACK_ID,
    PROP_TRACK_ID_RESET_MODE,
    PROP_INPUT_TENSOR_META,
    PROP_TENSOR_META_GIE_ID,
    PROP_USER_META_POOL_SIZE,
    PROP_SUB_BATCHES,
    PROP_SUB_BATCH_ERR_RECOVERY_TRIAL_CNT,
    PROP_OPERATE_ON_CLASS_IDS
};

struct MotApi {
    NvMOTStatus (*Init)(NvMOTConfig *, NvMOTContextHandle *, NvMOTConfigResponse *);
    void (*DeInit)(NvMOTContextHandle);
    NvMOTStatus (*Process)(NvMOTContextHandle, NvMOTProcessParams *, NvMOTTrackedObjBatch *);
    NvMOTStatus (*Query)(uint16_t, char *, NvMOTQuery *);
    NvMOTStatus (*RemoveStreams)(NvMOTContextHandle, NvMOTStreamId);
    /* Optional (DS: "Optional NvMOT_UpdateParams not implemented"). */
    NvMOTStatus (*UpdateParams)(NvMOTContextHandle, const std::string &);
};

struct SubBatch {
    NvMOTContextHandle ctx = nullptr;
    uint32_t max_targets = 256;
    /* G_MAXUINT marks a free sequence slot in dynamically allocated groups. */
    std::vector<guint> sources;
};

struct _GstNvTracker {
    GstBaseTransform parent;
    guint tracker_width;
    guint tracker_height;
    guint gpu_id;
    gchar *ll_config_file;
    gchar *ll_lib_file;
    guint tracking_surf_type;
    gint compute_hw;
    gboolean display_tracking_id;
    guint tracking_id_reset_mode;
    gboolean input_tensor_meta;
    guint tensor_meta_gie_id;
    guint user_meta_pool_size;
    gchar *sub_batches;
    gint sub_batch_err_recovery_trial_cnt;
    gchar *operate_on_class_ids;
    GArray *class_filter;

    GstVideoInfo vinfo;
    gboolean have_vinfo;
    gboolean dummy;
    gboolean dummy_warned;
    void *ll_handle;
    MotApi api;
    NvMOTContextHandle ctx;
    uint32_t max_targets;
    gboolean mask_output_required;
    std::vector<SubBatch> *batches;
    /* Default-context slots also need tenure-stable sequence indices. */
    std::vector<guint> *default_sources;
    /* The mux event identifies a pad; NvMOT can identify its camera differently. */
    std::map<guint, NvMOTStreamId> *stream_ids;
    gboolean dynamic_sub_batches;
};

G_DEFINE_TYPE(GstNvTracker, gst_nv_tracker, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nv_tracker_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_tracker_debug);

static GType gst_nv_tracker_compute_hw_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Default (GPU on dGPU, VIC on Jetson)", "default"},
                                        {1, "GPU", "gpu"},
                                        {2, "VIC", "vic"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvTrackerComputeHW", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static void parse_class_ids(GstNvTracker *self, const char *s)
{
    if (!self->class_filter)
        self->class_filter = g_array_new(FALSE, TRUE, sizeof(gboolean));
    g_array_set_size(self->class_filter, 0);
    if (!s || !s[0])
        return;
    std::vector<gint> ids;
    gint max_id = -1;
    const char *p = s;
    while (*p) {
        while (*p == ';' || *p == ',' || *p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p)
            break;
        ids.push_back((gint)v);
        if ((gint)v > max_id)
            max_id = (gint)v;
        p = end;
    }
    if (max_id < 0)
        return;
    g_array_set_size(self->class_filter, (guint)max_id + 1);
    for (gint id : ids) {
        if (id >= 0 && (guint)id < self->class_filter->len)
            g_array_index(self->class_filter, gboolean, (guint)id) = TRUE;
    }
}

static gboolean class_is_tracked(const GstNvTracker *self, gint class_id)
{
    if (!self->class_filter || self->class_filter->len == 0)
        return TRUE;
    if (class_id < 0 || (guint)class_id >= self->class_filter->len)
        return FALSE;
    return g_array_index(self->class_filter, gboolean, (guint)class_id);
}

static void mot_api_builtin(MotApi *api)
{
    api->Init = NvMOT_Init;
    api->DeInit = NvMOT_DeInit;
    api->Process = NvMOT_Process;
    api->Query = NvMOT_Query;
    api->RemoveStreams = NvMOT_RemoveStreams;
    api->UpdateParams = NvMOT_UpdateParams;
}

static void mot_close(GstNvTracker *self)
{
    if (self->batches) {
        for (SubBatch &b : *self->batches) {
            if (b.ctx && self->api.DeInit)
                self->api.DeInit(b.ctx);
        }
        self->batches->clear();
    }
    self->default_sources->assign(32, G_MAXUINT);
    self->stream_ids->clear();
    if (self->ctx && self->api.DeInit)
        self->api.DeInit(self->ctx);
    self->ctx = nullptr;
    if (self->ll_handle) {
        dlclose(self->ll_handle);
        self->ll_handle = nullptr;
    }
    memset(&self->api, 0, sizeof self->api);
}

static gboolean parse_source_number(const std::string &part, guint *value)
{
    if (part.empty())
        return FALSE;
    for (char c : part) {
        if (c < '0' || c > '9')
            return FALSE;
    }
    errno = 0;
    unsigned long n = strtoul(part.c_str(), nullptr, 10);
    if (errno || n > G_MAXUINT)
        return FALSE;
    *value = (guint)n;
    return TRUE;
}

/* Open gstnvtracker.cpp documents static "0,1;2" and dynamic "2:1" forms.
 * Keep every sequence slot, including holes after a source leaves, stable. */
static gboolean parse_sub_batches(const gchar *spec, std::vector<SubBatch> *out, gboolean *dynamic)
{
    out->clear();
    *dynamic = FALSE;
    if (!spec || !spec[0])
        return TRUE;
    std::string str(spec);
    const bool sizes = str.find(':') != std::string::npos;
    if (sizes && (str.find(';') != std::string::npos || str.find(',') != std::string::npos))
        return FALSE;
    *dynamic = sizes;
    const char group_sep = sizes ? ':' : ';';
    size_t from = 0;
    while (from <= str.size()) {
        size_t to = str.find(group_sep, from);
        std::string group = str.substr(from, to == std::string::npos ? to : to - from);
        if (group.empty())
            return FALSE;
        SubBatch batch;
        if (sizes) {
            guint capacity = 0;
            if (!parse_source_number(group, &capacity) || capacity == 0 || capacity > 1024)
                return FALSE;
            batch.sources.assign(capacity, G_MAXUINT);
        }
        else {
            size_t first = 0;
            while (first <= group.size()) {
                size_t last = group.find(',', first);
                guint id = 0;
                if (!parse_source_number(
                        group.substr(first, last == std::string::npos ? last : last - first), &id))
                    return FALSE;
                for (const SubBatch &prior : *out) {
                    for (guint existing : prior.sources)
                        if (existing == id)
                            return FALSE;
                }
                for (guint existing : batch.sources)
                    if (existing == id)
                        return FALSE;
                batch.sources.push_back(id);
                if (last == std::string::npos)
                    break;
                first = last + 1;
            }
        }
        out->push_back(std::move(batch));
        if (out->size() > 1024)
            return FALSE;
        if (to == std::string::npos)
            break;
        from = to + 1;
    }
    return TRUE;
}

static gboolean mot_init_context(GstNvTracker *self, const gchar *path, guint max_streams,
                                 NvMOTContextHandle *out, uint32_t *max_targets)
{
    char *cfg_path = const_cast<char *>(path);
    size_t path_len = cfg_path && cfg_path[0] ? strlen(cfg_path) + 1 : 0;
    if (path_len > UINT16_MAX)
        return FALSE;
    uint16_t cfg_len = (uint16_t)path_len;
    *max_targets = 256;
    if (self->api.Query) {
        NvMOTQuery q{};
        if (self->api.Query(cfg_len, cfg_path, &q) == NvMOTStatus_OK && q.maxTargetsPerStream)
            *max_targets = q.maxTargetsPerStream;
    }
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_ANY;
    cfg.maxStreams = max_streams;
    cfg.numTransforms = 0;
    cfg.miscConfig.gpuId = self->gpu_id;
    cfg.customConfigFilePathSize = cfg_len;
    cfg.customConfigFilePath = cfg_path;
    NvMOTConfigResponse resp{};
    *out = nullptr;
    return self->api.Init(&cfg, out, &resp) == NvMOTStatus_OK && *out;
}

static gboolean mot_open(GstNvTracker *self)
{
    mot_close(self);
    self->dummy = FALSE;
    self->mask_output_required = FALSE;
    if (!parse_sub_batches(self->sub_batches, self->batches, &self->dynamic_sub_batches)) {
        GST_WARNING_OBJECT(self, "invalid sub-batches; processing without sub-batches");
        self->batches->clear();
    }

    if (self->ll_lib_file && self->ll_lib_file[0]) {
        self->ll_handle = dlopen(self->ll_lib_file, RTLD_NOW | RTLD_LOCAL);
        if (self->ll_handle) {
            self->api.Init = (decltype(self->api.Init))dlsym(self->ll_handle, "NvMOT_Init");
            self->api.DeInit = (decltype(self->api.DeInit))dlsym(self->ll_handle, "NvMOT_DeInit");
            self->api.Process =
                (decltype(self->api.Process))dlsym(self->ll_handle, "NvMOT_Process");
            self->api.Query = (decltype(self->api.Query))dlsym(self->ll_handle, "NvMOT_Query");
            self->api.RemoveStreams =
                (decltype(self->api.RemoveStreams))dlsym(self->ll_handle, "NvMOT_RemoveStreams");
            self->api.UpdateParams =
                (decltype(self->api.UpdateParams))dlsym(self->ll_handle, "NvMOT_UpdateParams");
        }
        // mainstream change (#905): NVIDIA-only library paths use built-in NvMOT.
        if (!self->ll_handle) {
            GST_WARNING_OBJECT(self, "ll-lib-file dlopen failed (%s); using built-in tracker",
                               dlerror());
        }
        else if (!self->api.Init || !self->api.DeInit || !self->api.Process) {
            GST_WARNING_OBJECT(self, "ll-lib-file missing NvMOT_* symbols; using built-in tracker");
            dlclose(self->ll_handle);
            self->ll_handle = nullptr;
            memset(&self->api, 0, sizeof self->api);
        }
        if (!self->api.Init)
            mot_api_builtin(&self->api);
        if (self->ll_handle) {
            gchar *tracker_name = g_path_get_basename(self->ll_lib_file);
            self->mask_output_required = strcmp(tracker_name, "libnvds_nvmot_iou.so") != 0;
            g_free(tracker_name);
        }
    }
    else {
        mot_api_builtin(&self->api);
    }

    /* One config path applies to every sub-batch; a semicolon list selects
     * individual paths, as documented by the open DS property setter. */
    std::vector<std::string> paths;
    if (self->ll_config_file && self->ll_config_file[0]) {
        std::string spec(self->ll_config_file);
        size_t from = 0;
        while (from <= spec.size()) {
            size_t to = spec.find(';', from);
            paths.push_back(spec.substr(from, to == std::string::npos ? to : to - from));
            if (to == std::string::npos)
                break;
            from = to + 1;
        }
    }
    if (self->batches->empty()) {
        const gchar *path = paths.empty() ? nullptr : paths[0].c_str();
        if (!mot_init_context(self, path, 32, &self->ctx, &self->max_targets)) {
            GST_WARNING_OBJECT(self, "NvMOT_Init failed; dummy passthrough");
            mot_close(self);
            self->dummy = TRUE;
        }
        return TRUE;
    }
    if (paths.size() > 1 && paths.size() != self->batches->size()) {
        GST_WARNING_OBJECT(self, "ll-config-file count must match sub-batch count");
        mot_close(self);
        self->dummy = TRUE;
        return TRUE;
    }
    for (size_t i = 0; i < self->batches->size(); ++i) {
        SubBatch &b = (*self->batches)[i];
        const gchar *path = paths.empty()       ? nullptr
                            : paths.size() == 1 ? paths[0].c_str()
                                                : paths[i].c_str();
        if (!mot_init_context(self, path, b.sources.size(), &b.ctx, &b.max_targets)) {
            GST_WARNING_OBJECT(self, "NvMOT_Init failed for sub-batch %zu; dummy passthrough", i);
            mot_close(self);
            self->dummy = TRUE;
            return TRUE;
        }
    }
    return TRUE;
}

static gboolean locate_source(GstNvTracker *self, guint id, guint *batch_index, guint *seq_index,
                              gboolean allocate)
{
    for (guint b = 0; b < self->batches->size(); ++b) {
        const SubBatch &group = (*self->batches)[b];
        for (guint seq = 0; seq < group.sources.size(); ++seq) {
            if (group.sources[seq] == id) {
                *batch_index = b;
                *seq_index = seq;
                return TRUE;
            }
        }
    }
    if (!allocate || !self->dynamic_sub_batches)
        return FALSE;
    guint best = G_MAXUINT, least = G_MAXUINT;
    for (guint b = 0; b < self->batches->size(); ++b) {
        const SubBatch &group = (*self->batches)[b];
        guint used = 0;
        for (guint source : group.sources)
            used += source != G_MAXUINT;
        if (used < group.sources.size() && used < least) {
            best = b;
            least = used;
        }
    }
    if (best == G_MAXUINT)
        return FALSE;
    SubBatch &group = (*self->batches)[best];
    for (guint seq = 0; seq < group.sources.size(); ++seq) {
        if (group.sources[seq] == G_MAXUINT) {
            group.sources[seq] = id;
            *batch_index = best;
            *seq_index = seq;
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean locate_default_source(GstNvTracker *self, guint id, guint *seq_index,
                                      gboolean allocate)
{
    for (guint seq = 0; seq < self->default_sources->size(); ++seq) {
        if ((*self->default_sources)[seq] == id) {
            *seq_index = seq;
            return TRUE;
        }
    }
    if (!allocate)
        return FALSE;
    for (guint seq = 0; seq < self->default_sources->size(); ++seq) {
        if ((*self->default_sources)[seq] == G_MAXUINT) {
            (*self->default_sources)[seq] = id;
            *seq_index = seq;
            return TRUE;
        }
    }
    return FALSE;
}

static void gst_nv_tracker_set_property(GObject *obj, guint prop_id, const GValue *value,
                                        GParamSpec *pspec)
{
    GstNvTracker *self = GST_NVTRACKER(obj);
    switch (prop_id) {
        case PROP_TRACKER_WIDTH:
            self->tracker_width = g_value_get_uint(value);
            break;
        case PROP_TRACKER_HEIGHT:
            self->tracker_height = g_value_get_uint(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_LL_CONFIG_PATH:
            g_free(self->ll_config_file);
            self->ll_config_file = g_value_dup_string(value);
            break;
        case PROP_LL_LIB_PATH:
            g_free(self->ll_lib_file);
            self->ll_lib_file = g_value_dup_string(value);
            break;
        case PROP_SELECTIVE_TRACKING:
            self->tracking_surf_type = g_value_get_uint(value);
            break;
        case PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_enum(value);
            break;
        case PROP_DISPLAY_TRACK_ID:
            self->display_tracking_id = g_value_get_boolean(value);
            break;
        case PROP_TRACK_ID_RESET_MODE:
            self->tracking_id_reset_mode = g_value_get_uint(value);
            break;
        case PROP_INPUT_TENSOR_META:
            self->input_tensor_meta = g_value_get_boolean(value);
            break;
        case PROP_TENSOR_META_GIE_ID:
            self->tensor_meta_gie_id = g_value_get_uint(value);
            break;
        case PROP_USER_META_POOL_SIZE:
            self->user_meta_pool_size = g_value_get_uint(value);
            break;
        case PROP_SUB_BATCHES:
            g_free(self->sub_batches);
            self->sub_batches = g_value_dup_string(value);
            break;
        case PROP_SUB_BATCH_ERR_RECOVERY_TRIAL_CNT:
            self->sub_batch_err_recovery_trial_cnt = g_value_get_int(value);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_free(self->operate_on_class_ids);
            self->operate_on_class_ids = g_value_dup_string(value);
            parse_class_ids(self, self->operate_on_class_ids);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_tracker_get_property(GObject *obj, guint prop_id, GValue *value,
                                        GParamSpec *pspec)
{
    GstNvTracker *self = GST_NVTRACKER(obj);
    switch (prop_id) {
        case PROP_TRACKER_WIDTH:
            g_value_set_uint(value, self->tracker_width);
            break;
        case PROP_TRACKER_HEIGHT:
            g_value_set_uint(value, self->tracker_height);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_LL_CONFIG_PATH:
            g_value_set_string(value, self->ll_config_file);
            break;
        case PROP_LL_LIB_PATH:
            g_value_set_string(value, self->ll_lib_file);
            break;
        case PROP_SELECTIVE_TRACKING:
            g_value_set_uint(value, self->tracking_surf_type);
            break;
        case PROP_COMPUTE_HW:
            g_value_set_enum(value, self->compute_hw);
            break;
        case PROP_DISPLAY_TRACK_ID:
            g_value_set_boolean(value, self->display_tracking_id);
            break;
        case PROP_TRACK_ID_RESET_MODE:
            g_value_set_uint(value, self->tracking_id_reset_mode);
            break;
        case PROP_INPUT_TENSOR_META:
            g_value_set_boolean(value, self->input_tensor_meta);
            break;
        case PROP_TENSOR_META_GIE_ID:
            g_value_set_uint(value, self->tensor_meta_gie_id);
            break;
        case PROP_USER_META_POOL_SIZE:
            g_value_set_uint(value, self->user_meta_pool_size);
            break;
        case PROP_SUB_BATCHES:
            g_value_set_string(value, self->sub_batches);
            break;
        case PROP_SUB_BATCH_ERR_RECOVERY_TRIAL_CNT:
            g_value_set_int(value, self->sub_batch_err_recovery_trial_cnt);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_value_set_string(value, self->operate_on_class_ids ? self->operate_on_class_ids : "");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static gboolean gst_nv_tracker_start(GstBaseTransform *trans)
{
    GstNvTracker *self = GST_NVTRACKER(trans);
    mot_open(self);
    if (self->dummy && !self->dummy_warned) {
        GST_WARNING_OBJECT(self, "dummy passthrough (NvMOT not ready)");
        self->dummy_warned = TRUE;
    }
    return TRUE;
}

static gboolean gst_nv_tracker_stop(GstBaseTransform *trans)
{
    GstNvTracker *self = GST_NVTRACKER(trans);
    mot_close(self);
    self->dummy = FALSE;
    return TRUE;
}

/*
 * REST /api/v1/nvtracker/config-path (#381). DS gst_nv_tracker_sink_event reads
 * the file named by GST_NVEVENT_NVTRACKER_CONFIG_UPDATE and hands its text to
 * the optional NvMOT_UpdateParams (all streams; stream_id only picks a
 * sub-batch). Serialized event: runs between batches, so the low-level
 * library is quiesced as nvdstracker.h requires.
 *
 * FALSE (event not handled) when there is no NvMOT_UpdateParams or it fails,
 * as in DS, and also when the file cannot be read or is empty. DS logs that
 * case and still reports success; refusing lets the REST caller see it.
 */
static gboolean update_dynamic_config(GstNvTracker *self, const gchar *stream_id,
                                      const gchar *config_path)
{
    gchar *text = NULL;
    gsize len = 0;
    GError *err = NULL;
    NvMOTStatus st;

    if (!config_path || !config_path[0] || !g_file_get_contents(config_path, &text, &len, &err) ||
        len == 0) {
        GST_ERROR_OBJECT(self, "tracker-config-update stream %s: cannot read '%s': %s",
                         stream_id ? stream_id : "?", config_path ? config_path : "",
                         err ? err->message : "empty file");
        g_clear_error(&err);
        g_free(text);
        return FALSE;
    }
    NvMOTContextHandle target = self->ctx;
    if (!self->batches->empty()) {
        gchar *end = NULL;
        guint64 id = stream_id ? g_ascii_strtoull(stream_id, &end, 10) : G_MAXUINT64;
        guint batch_index = 0, seq_index = 0;
        if (!stream_id || !stream_id[0] || !end || *end || id > G_MAXUINT ||
            !locate_source(self, (guint)id, &batch_index, &seq_index, FALSE)) {
            GST_ERROR_OBJECT(self, "tracker-config-update: unknown stream %s",
                             stream_id ? stream_id : "");
            g_free(text);
            return FALSE;
        }
        target = (*self->batches)[batch_index].ctx;
    }
    if (self->dummy || !target || !self->api.UpdateParams) {
        GST_WARNING_OBJECT(self, "no NvMOT_UpdateParams; cannot apply dynamic config %s",
                           config_path);
        g_free(text);
        return FALSE;
    }
    std::string config(text, len);
    g_free(text);
    st = self->api.UpdateParams(target, config);
    if (st != NvMOTStatus_OK) {
        GST_ERROR_OBJECT(self, "NvMOT_UpdateParams(%s) failed: %d", config_path, (int)st);
        return FALSE;
    }
    GST_INFO_OBJECT(self, "dynamic config %s applied (stream %s)", config_path,
                    stream_id ? stream_id : "?");
    return TRUE;
}

static void reset_source_context(GstNvTracker *self, NvMOTContextHandle ctx, guint id, guint seq)
{
    if (!ctx || !self->api.Process)
        return;
    /* NvMOT_RemoveStreams takes a bit mask. Raw pad indices are not safe
     * masks (zero matches every stream), so reset this exact stream instead. */
    NvMOTFrame frame{};
    frame.streamID = id;
    frame.seq_index = seq;
    frame.reset = true;
    NvMOTProcessParams params{};
    params.numFrames = 1;
    params.frameList = &frame;
    NvMOTTrackedObjList list{};
    NvMOTTrackedObjBatch out{};
    out.list = &list;
    out.numAllocated = 1;
    self->api.Process(ctx, &params, &out);
}

static void remember_stream_id(GstNvTracker *self, guint pad_id, guint seq, NvMOTContextHandle ctx,
                               NvMOTStreamId stream_id)
{
    auto old = self->stream_ids->find(pad_id);
    if (old != self->stream_ids->end() && old->second != stream_id)
        reset_source_context(self, ctx, old->second, seq);
    (*self->stream_ids)[pad_id] = stream_id;
}

static void release_source(GstNvTracker *self, guint id)
{
    guint group = 0, seq = 0;
    gboolean default_context = self->batches->empty();
    if (default_context ? !locate_default_source(self, id, &seq, FALSE)
                        : !locate_source(self, id, &group, &seq, FALSE))
        return;
    auto known = self->stream_ids->find(id);
    if (known != self->stream_ids->end()) {
        NvMOTContextHandle ctx = default_context ? self->ctx : (*self->batches)[group].ctx;
        reset_source_context(self, ctx, known->second, seq);
        self->stream_ids->erase(known);
    }
    if (default_context)
        (*self->default_sources)[seq] = G_MAXUINT;
    else if (self->dynamic_sub_batches)
        (*self->batches)[group].sources[seq] = G_MAXUINT;
}

static gboolean gst_nv_tracker_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvTracker *self = GST_NVTRACKER(trans);

    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_STREAM_EOS ||
        (guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_PAD_DELETED) {
        const GstStructure *str = gst_event_get_structure(event);
        guint source_id = 0;
        if (str && (gst_structure_get_uint(str, "source-id", &source_id) ||
                    gst_structure_get_uint(str, "source_id", &source_id)))
            release_source(self, source_id);
    }
    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE) {
        gchar *stream_id = NULL;
        gchar *config_path = NULL;
        gboolean ok;

        gst_nvevent_parse_nvtracker_config_update(event, &stream_id, &config_path);
        ok = update_dynamic_config(self, stream_id, config_path);
        g_free(stream_id);
        g_free(config_path);
        if (!ok) {
            gst_event_unref(event);
            return FALSE;
        }
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nv_tracker_parent_class)->sink_event(trans, event);
}

static gboolean gst_nv_tracker_set_caps(GstBaseTransform *trans, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvTracker *self = GST_NVTRACKER(trans);
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
    return TRUE;
}

static guint frame_dim(const NvDsFrameMeta *fm, gboolean width, const GstNvTracker *self)
{
    guint v = width ? fm->source_frame_width : fm->source_frame_height;
    if (!v)
        v = width ? fm->pipeline_width : fm->pipeline_height;
    if (!v && self->have_vinfo)
        v = width ? (guint)GST_VIDEO_INFO_WIDTH(&self->vinfo)
                  : (guint)GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    if (!v)
        v = width ? self->tracker_width : self->tracker_height;
    return v ? v : 1;
}

static gboolean clip_bbox(float fw, float fh, float *left, float *top, float *width, float *height)
{
    if (*left < 0.f) {
        *width += *left;
        *left = 0.f;
    }
    if (*top < 0.f) {
        *height += *top;
        *top = 0.f;
    }
    if (*left + *width > fw)
        *width = fw - *left;
    if (*top + *height > fh)
        *height = fh - *top;
    return *width > 0.f && *height > 0.f;
}

/* mainstream change (#466): MaskTracker writes the SAM2 mask into the
 * NvMOT buffer the plugin allocated. Copy that bbox-sized mask onto the
 * object the probe and nvdsosd read. A null buffer makes Process fail closed
 * and the detector id stays untracked. */
static void prepare_mask_slots(std::vector<NvMOTTrackedObj> *outs, std::vector<float> *storage,
                               uint32_t width, uint32_t height)
{
    const uint32_t elems = width * height;
    if (!outs || !storage || elems == 0 || outs->empty())
        return;
    storage->assign((size_t)outs->size() * elems, 0.f);
    __atomic_fetch_add(&g_mask_alloc_bytes, storage->size() * sizeof(float), __ATOMIC_RELAXED);
    for (size_t i = 0; i < outs->size(); i++) {
        NvMOTMask &mask = (*outs)[i].mask;
        mask.data = storage->data() + i * elems;
        mask.allocatedSize = elems;
        mask.width = 0;
        mask.height = 0;
    }
}

static void attach_mask(NvDsObjectMeta *om, const NvMOTTrackedObj &to)
{
    const uint32_t width = to.mask.width;
    const uint32_t height = to.mask.height;
    if (!om || !to.mask.data || width == 0 || height == 0)
        return;
    const size_t bytes = (size_t)width * height * sizeof(float);
    g_free(om->mask_params.data);
    om->mask_params.data = (float *)g_malloc(bytes);
    if (!om->mask_params.data) {
        om->mask_params.size = 0;
        om->mask_params.width = 0;
        om->mask_params.height = 0;
        return;
    }
    memcpy(om->mask_params.data, to.mask.data, bytes);
    om->mask_params.width = width;
    om->mask_params.height = height;
    om->mask_params.size = (unsigned int)bytes;
    om->mask_params.threshold = 0.5f;
}

/* mainstream change (#468): copy_func is invoked with the NvDsUserMeta and
 * returns a new payload. release_func receives the user meta, not the bytes. */
static gpointer copy_user_float2(gpointer data, gpointer user)
{
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    (void)user;
    if (!src || !src->user_meta_data)
        return NULL;
    return g_memdup2(src->user_meta_data, sizeof(float) * 2);
}

static gpointer copy_user_bbox3d(gpointer data, gpointer user)
{
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    (void)user;
    if (!src || !src->user_meta_data)
        return NULL;
    return g_memdup2(src->user_meta_data, sizeof(NvDsObj3DBbox));
}

static void release_user_alloc(gpointer data, gpointer user)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user;
    if (!um)
        return;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

static void attach_world_meta(NvDsObjectMeta *om, NvDsBatchMeta *batch, const NvMOTTrackedObj *to)
{
    float *feet;
    NvDsObj3DBbox *box;
    NvDsUserMeta *um;
    if (!om || !batch || !to || !(to->bbox3DWorld.xLen > 0.f))
        return;
    feet = (float *)g_malloc(sizeof(float) * 2);
    if (!feet)
        return;
    feet[0] = to->ptWorldFeet[0];
    feet[1] = to->ptWorldFeet[1];
    um = nvds_acquire_user_meta_from_pool(batch);
    if (!um) {
        g_free(feet);
        return;
    }
    um->user_meta_data = feet;
    um->base_meta.meta_type = NVDS_OBJ_WORLD_FOOT_LOCATION;
    um->base_meta.copy_func = copy_user_float2;
    um->base_meta.release_func = release_user_alloc;
    nvds_add_user_meta_to_obj(om, um);

    box = (NvDsObj3DBbox *)g_malloc0(sizeof *box);
    if (!box)
        return;
    *box = to->bbox3DWorld;
    um = nvds_acquire_user_meta_from_pool(batch);
    if (!um) {
        g_free(box);
        return;
    }
    um->user_meta_data = box;
    um->base_meta.meta_type = NVDS_OBJ_3D_META;
    um->base_meta.copy_func = copy_user_bbox3d;
    um->base_meta.release_func = release_user_alloc;
    nvds_add_user_meta_to_obj(om, um);
}

static void apply_display_id(NvDsObjectMeta *om)
{
    gchar *old = om->text_params.display_text;
    if (old && old[0])
        om->text_params.display_text = g_strdup_printf("%s %lu", old, (unsigned long)om->object_id);
    else
        om->text_params.display_text = g_strdup_printf("%lu", (unsigned long)om->object_id);
    g_free(old);
}

/* mainstream change (#467): the open 3D tracker crops the mux surface for pose
 * and ReID. batch_id is the surfaceList slot the mux already documents. */
static NvBufSurface *peek_nvbuf(GstBuffer *buf)
{
    if (!buf)
        return NULL;
    return (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
}

static void process_group(GstNvTracker *self, const std::vector<NvDsFrameMeta *> &frames,
                          const std::vector<guint> &seq_indices, NvMOTContextHandle ctx,
                          uint32_t max_targets, NvBufSurface *surface)
{
    if (!ctx || !self->api.Process || frames.empty())
        return;

    const uint32_t nframes = (uint32_t)frames.size();
    const uint32_t cap = max_targets ? max_targets : 256;
    std::vector<std::vector<NvMOTObjToTrack>> dets(nframes);
    std::vector<std::vector<NvMOTTrackedObj>> outs(nframes);
    std::vector<std::vector<float>> mask_storage(nframes);
    std::vector<NvMOTFrame> mot_frames(nframes);
    std::vector<NvMOTTrackedObjList> lists(nframes);
    std::vector<NvBufSurfaceParams *> surf_slot(nframes, nullptr);

    for (uint32_t f = 0; f < nframes; f++) {
        NvDsFrameMeta *fm = frames[f];
        guint fw = frame_dim(fm, TRUE, self);
        guint fh = frame_dim(fm, FALSE, self);
        float tw = self->tracker_width ? (float)self->tracker_width : (float)fw;
        float th = self->tracker_height ? (float)self->tracker_height : (float)fh;
        float sx = tw / (float)fw;
        float sy = th / (float)fh;

        dets[f].reserve(cap);
        for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol && dets[f].size() < cap;
             ol = ol->next) {
            NvDsObjectMeta *om = (NvDsObjectMeta *)ol->data;
            if (!om || !class_is_tracked(self, om->class_id))
                continue;
            NvMOTObjToTrack o{};
            o.classId = (NvMOTClassId)om->class_id;
            o.bbox.x = om->rect_params.left * sx;
            o.bbox.y = om->rect_params.top * sy;
            o.bbox.width = om->rect_params.width * sx;
            o.bbox.height = om->rect_params.height * sy;
            o.confidence = om->confidence;
            o.doTracking = true;
            o.pPreservedData = om;
            dets[f].push_back(o);
        }

        outs[f].resize(cap);
        if (self->mask_output_required)
            prepare_mask_slots(&outs[f], &mask_storage[f],
                               self->tracker_width ? self->tracker_width : fw,
                               self->tracker_height ? self->tracker_height : fh);
        mot_frames[f] = {};
        mot_frames[f].streamID = fm->source_id;
        mot_frames[f].seq_index = seq_indices[f];
        mot_frames[f].frameNum = (NvMOTFrameNum)fm->frame_num;
        mot_frames[f].srcFrameWidth = fw;
        mot_frames[f].srcFrameHeight = fh;
        mot_frames[f].doTracking = true;
        mot_frames[f].objectsIn.list = dets[f].empty() ? nullptr : dets[f].data();
        mot_frames[f].objectsIn.numAllocated = (uint32_t)dets[f].size();
        mot_frames[f].objectsIn.numFilled = (uint32_t)dets[f].size();
        mot_frames[f].objectsIn.detectionDone = fm->bInferDone ? true : false;
        mot_frames[f].timeMeta.frameNum = (NvMOTFrameNum)fm->frame_num;
        mot_frames[f].timeMeta.localTimestamp = NvDsCurrentTimestampNs();
        if (fm->ntp_timestamp) {
            mot_frames[f].timeMeta.frameTimeStamp = fm->ntp_timestamp;
            mot_frames[f].timeMeta.frameTimeValid = true;
        }
        else if (GST_CLOCK_TIME_IS_VALID((GstClockTime)fm->buf_pts)) {
            mot_frames[f].timeMeta.frameTimeStamp = fm->buf_pts;
            mot_frames[f].timeMeta.frameTimeValid = true;
        }

        lists[f] = {};
        lists[f].streamID = mot_frames[f].streamID;
        lists[f].frameNum = mot_frames[f].frameNum;
        lists[f].list = outs[f].data();
        lists[f].numAllocated = cap;
        if (surface && surface->surfaceList && fm->batch_id < surface->numFilled) {
            surf_slot[f] = &surface->surfaceList[fm->batch_id];
            mot_frames[f].numBuffers = 1;
            mot_frames[f].bufferList = &surf_slot[f];
        }
    }

    NvMOTProcessParams params{};
    params.numFrames = nframes;
    params.frameList = mot_frames.data();
    NvMOTTrackedObjBatch batch_out{};
    batch_out.list = lists.data();
    batch_out.numAllocated = nframes;
    batch_out.numFilled = nframes;

    if (self->api.Process(ctx, &params, &batch_out) != NvMOTStatus_OK)
        return;

    uint32_t nout = batch_out.numFilled < nframes ? batch_out.numFilled : nframes;
    for (uint32_t f = 0; f < nout; f++) {
        NvDsFrameMeta *fm = frames[f];
        guint fw = frame_dim(fm, TRUE, self);
        guint fh = frame_dim(fm, FALSE, self);
        float tw = self->tracker_width ? (float)self->tracker_width : (float)fw;
        float th = self->tracker_height ? (float)self->tracker_height : (float)fh;
        float sx = (float)fw / tw;
        float sy = (float)fh / th;
        const NvMOTTrackedObjList &tl = lists[f];
        for (uint32_t i = 0; i < tl.numFilled; i++) {
            const NvMOTTrackedObj &to = tl.list[i];
            if (!to.associatedObjectIn || !to.associatedObjectIn->pPreservedData)
                continue;
            NvDsObjectMeta *om = (NvDsObjectMeta *)to.associatedObjectIn->pPreservedData;
            om->object_id = to.trackingId;
            om->tracker_confidence = to.confidence;
            attach_mask(om, to);
            float left = to.bbox.x * sx;
            float top = to.bbox.y * sy;
            float width = to.bbox.width * sx;
            float height = to.bbox.height * sy;
            om->tracker_bbox_info.org_bbox_coords.left = left;
            om->tracker_bbox_info.org_bbox_coords.top = top;
            om->tracker_bbox_info.org_bbox_coords.width = width;
            om->tracker_bbox_info.org_bbox_coords.height = height;
            if (clip_bbox((float)fw, (float)fh, &left, &top, &width, &height)) {
                om->rect_params.left = left;
                om->rect_params.top = top;
                om->rect_params.width = width;
                om->rect_params.height = height;
            }
            attach_world_meta(om, fm->base_meta.batch_meta, &to);
            if (self->display_tracking_id)
                apply_display_id(om);
        }
    }
}

static void process_batch(GstNvTracker *self, NvDsBatchMeta *batch, NvBufSurface *surface)
{
    if (self->batches->empty()) {
        std::vector<NvDsFrameMeta *> frames;
        std::vector<guint> seq;
        for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
            if (!fm)
                continue;
            guint slot = 0;
            if (!locate_default_source(self, fm->pad_index, &slot, TRUE)) {
                GST_WARNING_OBJECT(self, "source %u has no default tracker slot", fm->pad_index);
                continue;
            }
            NvMOTStreamId stream_id = fm->source_id;
            remember_stream_id(self, fm->pad_index, slot, self->ctx, stream_id);
            frames.push_back(fm);
            seq.push_back(slot);
        }
        process_group(self, frames, seq, self->ctx, self->max_targets, surface);
        return;
    }
    const size_t count = self->batches->size();
    std::vector<std::vector<NvDsFrameMeta *>> groups(count);
    std::vector<std::vector<guint>> seqs(count);
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        if (!fm)
            continue;
        guint id = fm->pad_index;
        guint group = 0, seq = 0;
        if (!locate_source(self, id, &group, &seq, TRUE)) {
            GST_WARNING_OBJECT(self, "source %u has no sub-batch slot", id);
            continue;
        }
        NvMOTStreamId stream_id = fm->source_id;
        remember_stream_id(self, id, seq, (*self->batches)[group].ctx, stream_id);
        groups[group].push_back(fm);
        seqs[group].push_back(seq);
    }
    /* Contexts and frame lists are disjoint. Preserve each group's sequence
     * order, then join before exposing the buffer downstream. */
    std::vector<std::thread> workers;
    for (size_t i = 0; i < count; ++i) {
        if (groups[i].empty())
            continue;
        workers.emplace_back([&, i]() {
            SubBatch &b = (*self->batches)[i];
            process_group(self, groups[i], seqs[i], b.ctx, b.max_targets, surface);
        });
    }
    for (std::thread &worker : workers)
        worker.join();
}

static GstFlowReturn gst_nv_tracker_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvTracker *self = GST_NVTRACKER(trans);
    if (self->dummy)
        return GST_FLOW_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_FLOW_OK;
    nvds_acquire_meta_lock(batch);
    process_batch(self, batch, peek_nvbuf(buf));
    nvds_release_meta_lock(batch);
    return GST_FLOW_OK;
}

static void gst_nv_tracker_finalize(GObject *obj)
{
    GstNvTracker *self = GST_NVTRACKER(obj);
    mot_close(self);
    g_free(self->ll_config_file);
    g_free(self->ll_lib_file);
    g_free(self->sub_batches);
    g_free(self->operate_on_class_ids);
    if (self->class_filter)
        g_array_unref(self->class_filter);
    delete self->batches;
    delete self->default_sources;
    delete self->stream_ids;
    G_OBJECT_CLASS(gst_nv_tracker_parent_class)->finalize(obj);
}

static void gst_nv_tracker_class_init(GstNvTrackerClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_tracker_debug, "nvtracker", 0, "nvtracker");

    gobject_class->set_property = gst_nv_tracker_set_property;
    gobject_class->get_property = gst_nv_tracker_get_property;
    gobject_class->finalize = gst_nv_tracker_finalize;

    g_object_class_install_property(
        gobject_class, PROP_TRACKER_WIDTH,
        g_param_spec_uint(
            "tracker-width", "Tracker Width",
            "Frame width at which the tracker should operate, in pixels", 0, G_MAXUINT,
            DEFAULT_TRACKER_WIDTH,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_TRACKER_HEIGHT,
        g_param_spec_uint(
            "tracker-height", "Tracker Height",
            "Frame height at which the tracker should operate, in pixels", 0, G_MAXUINT,
            DEFAULT_TRACKER_HEIGHT,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint(
            "gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_LL_CONFIG_PATH,
        g_param_spec_string("ll-config-file", "Low-level library config file",
                            "Low-level library config file path", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_LL_LIB_PATH,
        g_param_spec_string("ll-lib-file", "Low-level library file path",
                            "Low-level library file path", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_SELECTIVE_TRACKING,
        g_param_spec_uint(
            "tracking-surface-type", "Set Tracking Surface Type",
            "Set Tracking Surface Type, default is ALL, "
            "(1) => SPOT Surface, (2) => AISLE Surface",
            0, G_MAXUINT, 0,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_COMPUTE_HW,
        g_param_spec_enum("compute-hw", "compute-hw", "Compute Scaling HW",
                          gst_nv_tracker_compute_hw_get_type(), 0,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_DISPLAY_TRACK_ID,
        g_param_spec_boolean("display-tracking-id", "Display tracking id in object text",
                             "Display tracking id in object text", DEFAULT_DISPLAY_TRACKING_ID,
                             G_PARAM_READWRITE));
    g_object_class_install_property(
        gobject_class, PROP_TRACK_ID_RESET_MODE,
        g_param_spec_uint(
            "tracking-id-reset-mode", "Tracking ID reset mode",
            "Tracking ID reset mode when stream reset or EOS happens", 0, TRACK_ID_RESET_MODE_MAX,
            0,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_INPUT_TENSOR_META,
        g_param_spec_boolean("input-tensor-meta",
                             "Use preprocess tensormeta if available for tensor-meta-gie-id",
                             "Use preprocess tensormeta if available for tensor-meta-gie-id",
                             DEFAULT_INPUT_TENSOR_META, G_PARAM_READWRITE));
    g_object_class_install_property(
        gobject_class, PROP_TENSOR_META_GIE_ID,
        g_param_spec_uint(
            "tensor-meta-gie-id",
            "Tensor Meta GIE ID to be used, property valid only if input-tensor-meta is TRUE",
            "Tensor Meta GIE ID to be used, property valid only if input-tensor-meta is TRUE", 0,
            G_MAXUINT, 0,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_USER_META_POOL_SIZE,
        g_param_spec_uint(
            "user-meta-pool-size", "User Meta Pool Size", "Tracker user meta buffer pool size", 1,
            G_MAXUINT, DEFAULT_USER_META_POOL_SIZE,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_SUB_BATCHES,
        g_param_spec_string("sub-batches", "List of sub batces to be processed parallelly",
                            "Configuration of sub-batches", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_SUB_BATCH_ERR_RECOVERY_TRIAL_CNT,
        g_param_spec_int(
            "sub-batch-err-recovery-trial-cnt",
            "Number of max. trials to reinitialize the low level tracker library of a sub-batch "
            "in case of a processing failure",
            "Number of max. trials to reinitialize the low level tracker library of a sub-batch "
            "in case of a processing failure. -1 corresponds to infinite trials.",
            -1, G_MAXINT, DEFAULT_SUB_BATCH_ERR_RECOVERY_TRIALS,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_CLASS_IDS,
        g_param_spec_string(
            "operate-on-class-ids", "Operate on Class ids",
            "Class IDs of objects on which this tracker must operate. "
            "Semicolon separated integer array.",
            "",
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(
        gstelement_class, "NvTracker plugin", "NvTracker functionality",
        "Gstreamer object tracking element", "mainstream contributors");

    bt->start = GST_DEBUG_FUNCPTR(gst_nv_tracker_start);
    bt->stop = GST_DEBUG_FUNCPTR(gst_nv_tracker_stop);
    bt->set_caps = GST_DEBUG_FUNCPTR(gst_nv_tracker_set_caps);
    bt->transform_ip = GST_DEBUG_FUNCPTR(gst_nv_tracker_transform_ip);
    bt->sink_event = GST_DEBUG_FUNCPTR(gst_nv_tracker_sink_event);
    bt->passthrough_on_same_caps = TRUE;
    bt->transform_ip_on_passthrough = TRUE;
}

static void gst_nv_tracker_init(GstNvTracker *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
    self->tracker_width = DEFAULT_TRACKER_WIDTH;
    self->tracker_height = DEFAULT_TRACKER_HEIGHT;
    self->gpu_id = DEFAULT_GPU_ID;
    self->display_tracking_id = DEFAULT_DISPLAY_TRACKING_ID;
    self->tracking_id_reset_mode = DEFAULT_TRACK_ID_RESET_MODE;
    self->user_meta_pool_size = DEFAULT_USER_META_POOL_SIZE;
    self->operate_on_class_ids = g_strdup("");
    self->class_filter = g_array_new(FALSE, TRUE, sizeof(gboolean));
    self->max_targets = 256;
    self->batches = new std::vector<SubBatch>();
    self->default_sources = new std::vector<guint>(32, G_MAXUINT);
    self->stream_ids = new std::map<guint, NvMOTStreamId>();
}

gboolean gst_nvtracker_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvtracker", GST_RANK_PRIMARY, GST_TYPE_NVTRACKER);
}
