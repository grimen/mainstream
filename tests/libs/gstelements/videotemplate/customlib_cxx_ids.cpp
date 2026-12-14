/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Open IDSCustomLibrary used by the video-template ABI tests and the can-orientation-shaped AMD
 * gate. It is not the closed libnvds_vpicanmatch.so and does not read it.
 *
 * CreateCustomAlgoCtx takes the GObject* the factory passes (the element).
 * DSCustom_CreateParams arrives only through SetInitParams.
 *
 * Orientation, when a config-file property has been accepted:
 *   yaw = ((column + 0.5) / width - center) * 360 * can_width
 * column is the brightest Y column. center defaults to 0.5 and can_width to
 * 1 when the file exists but those keys are absent. Missing config-file
 * makes SetProperty return false.
 *
 * User meta matches deepstream_can_context.hpp:
 *   kNvDsCanResultMeta = NVDS_GST_CUSTOM_META + 100
 *   struct NvDsCanContextResultMeta { float rotation; };
 * That header is not included (it pulls ds3d). The app probe formats
 * "yaw: %.03f" from rotation; this library also attaches that display text.
 */
#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdexcept>
#include <string>
#include <vector>

typedef void *cudaStream_t;
#include "nvdscustomlib_interface.hpp"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

#define EXPORT __attribute__((visibility("default")))

/* Same payload as NvDsCanContextResultMeta. */
struct CanResult {
    float rotation;
};

static const NvDsMetaType kCanResultMeta = (NvDsMetaType)(NVDS_GST_CUSTOM_META + 100);

static GObject *g_factory_obj = NULL;
static int g_factory_was_element = 0;
static int g_inflight = 0;
static int g_last_event = 0;

extern "C" EXPORT int ids_test_factory_was_element(void)
{
    return g_factory_was_element;
}

extern "C" EXPORT GObject *ids_test_factory_object(void)
{
    return g_factory_obj;
}

extern "C" EXPORT int ids_test_inflight(void)
{
    return g_inflight;
}

extern "C" EXPORT int ids_test_last_event(void)
{
    return g_last_event;
}

static gpointer can_result_copy(gpointer data, gpointer user_data)
{
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    CanResult *copy;

    (void)user_data;
    if (!src || !src->user_meta_data)
        return NULL;
    copy = (CanResult *)g_malloc(sizeof(CanResult));
    *copy = *(CanResult *)src->user_meta_data;
    return copy;
}

static void can_result_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;

    (void)user_data;
    if (!um)
        return;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

static int caps_have_format(GstCaps *caps, const char *fmt)
{
    guint i;

    if (!caps || gst_caps_is_empty(caps) || gst_caps_is_any(caps))
        return 0;
    for (i = 0; i < gst_caps_get_size(caps); i++) {
        const char *got = gst_structure_get_string(gst_caps_get_structure(caps, i), "format");
        if (got && strcmp(got, fmt) == 0)
            return 1;
    }
    return 0;
}

static int brightest_column(const uint8_t *base, int width, int height, int pitch, int bpp)
{
    int best_x = 0;
    uint64_t best = 0;
    int x, y;

    if (bpp < 1)
        bpp = 1;
    for (x = 0; x < width; x++) {
        uint64_t sum = 0;
        if ((x + 1) * bpp > pitch)
            break;
        for (y = 0; y < height; y++) {
            const uint8_t *p = base + (size_t)y * (size_t)pitch + (size_t)x * (size_t)bpp;
            if (bpp == 1)
                sum += p[0];
            else {
                /* Rec.601 integer luma so a white RGBA column beats black. */
                sum += (77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8;
            }
        }
        if (sum > best) {
            best = sum;
            best_x = x;
        }
    }
    return best_x;
}

static int copy_device_plane(void *dst, const void *src, size_t bytes, int gpu)
{
    void *hip;
    typedef int (*SetDeviceFn)(int);
    typedef int (*MemcpyFn)(void *, const void *, size_t, int);
    SetDeviceFn set_device;
    MemcpyFn memcpy_fn;
    int rc = -1;

    hip = dlopen("libamdhip64.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!hip)
        hip = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
    if (!hip)
        return -1;
    set_device = (SetDeviceFn)dlsym(hip, "hipSetDevice");
    memcpy_fn = (MemcpyFn)dlsym(hip, "hipMemcpy");
    /* hipMemcpyDeviceToHost is 2. The plugin does not link libamdhip64. */
    if (set_device && memcpy_fn && set_device(gpu) == 0 && memcpy_fn(dst, src, bytes, 2) == 0)
        rc = 0;
    dlclose(hip);
    return rc;
}

class IdsLibrary : public IDSCustomLibrary {
  public:
    IdsLibrary()
        : result_(BufferResult::Buffer_Ok), mode_("contract"), mode_explicit_(false),
          config_ok_(false), center_(0.5f), can_width_(1.f), gpu_id_(0), in_caps_(NULL),
          out_caps_(NULL), held_(NULL)
    {
    }

    ~IdsLibrary() override
    {
        if (async_buffer_) {
            gst_mini_object_weak_unref(GST_MINI_OBJECT_CAST(async_buffer_), async_released, this);
            gst_buffer_unref(async_buffer_);
        }
        if (held_) {
            gst_buffer_unref(held_);
            held_ = NULL;
            if (g_inflight > 0)
                g_inflight--;
        }
        if (in_caps_)
            gst_caps_unref(in_caps_);
        if (out_caps_)
            gst_caps_unref(out_caps_);
    }

    bool SetInitParams(DSCustom_CreateParams *params) override
    {
        const char *fault = getenv("MAINSTREAM_TEST_CXX_FAULT");
        if (fault && strcmp(fault, "init_throw_std") == 0)
            throw std::runtime_error("init boom");
        if (fault && strcmp(fault, "init_throw_int") == 0)
            throw 7;
        if (fault && strcmp(fault, "init_false") == 0)
            return false;
        if (throw_op_ == "init")
            throw std::runtime_error("set_init boom");
        if (in_caps_) {
            gst_caps_unref(in_caps_);
            in_caps_ = NULL;
        }
        if (out_caps_) {
            gst_caps_unref(out_caps_);
            out_caps_ = NULL;
        }
        if (!params)
            return true;
        gpu_id_ = params->m_gpuId;
        element_ = params->m_element;
        if (params->m_inCaps)
            in_caps_ = gst_caps_ref(params->m_inCaps);
        if (params->m_outCaps)
            out_caps_ = gst_caps_ref(params->m_outCaps);
        return true;
    }

    bool SetProperty(Property &prop) override
    {
        if (prop.key == "throw") {
            if (prop.value == "prop")
                throw std::runtime_error("prop boom");
            throw_op_ = prop.value;
            return true;
        }
        if (prop.key == "reject")
            return false;
        if (prop.key == "result") {
            if (prop.value == "ok")
                result_ = BufferResult::Buffer_Ok;
            else if (prop.value == "drop")
                result_ = BufferResult::Buffer_Drop;
            else if (prop.value == "async")
                result_ = BufferResult::Buffer_Async;
            else if (prop.value == "error")
                result_ = BufferResult::Buffer_Error;
            else if (prop.value == "unknown")
                result_ = static_cast<BufferResult>(99);
            else
                return false;
            return true;
        }
        if (prop.key == "mode") {
            if (prop.value != "contract" && prop.value != "orient" && prop.value != "hold" &&
                prop.value != "async-eos")
                return false;
            mode_ = prop.value;
            mode_explicit_ = true;
            return true;
        }
        if (prop.key == "config-file") {
            if (!load_config(prop.value))
                return false;
            if (!mode_explicit_)
                mode_ = "orient";
            return true;
        }
        return true;
    }

    bool HandleEvent(GstEvent *event) override
    {
        if (throw_op_ == "event")
            throw std::runtime_error("event boom");
        g_last_event = event ? (int)GST_EVENT_TYPE(event) : 0;
        if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS && async_buffer_) {
            GstBuffer *buffer = async_buffer_;
            async_buffer_ = nullptr;
            gst_mini_object_weak_unref(GST_MINI_OBJECT_CAST(buffer), async_released, this);
            return gst_pad_push(GST_BASE_TRANSFORM_SRC_PAD(element_), buffer) == GST_FLOW_OK;
        }
        return true;
    }

    char *QueryProperties() override
    {
        if (throw_op_ == "query")
            throw std::runtime_error("query boom");
        return g_strdup("cxx-ids");
    }

    GstCaps *GetCompatibleCaps(GstPadDirection direction, GstCaps *in_caps,
                               GstCaps *othercaps) override
    {
        (void)direction;
        if (throw_op_ == "caps")
            throw std::runtime_error("caps boom");
        if (othercaps && !caps_have_format(in_caps, "RGB") && !caps_have_format(othercaps, "RGB"))
            return othercaps;
        if (othercaps)
            gst_caps_unref(othercaps);
        return gst_caps_new_empty();
    }

    BufferResult ProcessBuffer(GstBuffer *inbuf) override
    {
        if (throw_op_ == "process")
            throw std::runtime_error("process boom");
        if (mode_ == "async-eos") {
            if (async_buffer_)
                return BufferResult::Buffer_Error;
            async_buffer_ = inbuf;
            /* The callback takes ownership on Buffer_Async. Observe early
             * release so the regression fails without dereferencing a freed buffer. */
            gst_mini_object_weak_ref(GST_MINI_OBJECT_CAST(inbuf), async_released, this);
            return BufferResult::Buffer_Async;
        }
        if (mode_ == "hold") {
            if (held_) {
                gst_buffer_unref(held_);
                if (g_inflight > 0)
                    g_inflight--;
                held_ = NULL;
            }
            if (inbuf) {
                held_ = gst_buffer_ref(inbuf);
                g_inflight++;
            }
            return result_;
        }
        if (mode_ == "orient")
            return orient(inbuf);
        return result_;
    }

  private:
    static void async_released(gpointer data, GstMiniObject *)
    {
        static_cast<IdsLibrary *>(data)->async_buffer_ = nullptr;
    }

    bool load_config(const std::string &path)
    {
        FILE *f;
        char line[512];

        if (path.empty())
            return false;
        f = fopen(path.c_str(), "r");
        if (!f)
            return false;
        center_ = 0.5f;
        can_width_ = 1.f;
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            char *end = NULL;
            while (*p == ' ' || *p == '\t')
                p++;
            if (strncmp(p, "center:", 7) == 0)
                center_ = strtof(p + 7, &end);
            else if (strncmp(p, "can_width:", 10) == 0)
                can_width_ = strtof(p + 10, &end);
        }
        fclose(f);
        config_ok_ = true;
        return true;
    }

    bool read_surface(GstBuffer *inbuf, int *column, int *width)
    {
        NvBufSurface *surf;
        NvBufSurfaceParams *sp;
        int w, h, pitch, bpp;
        uint32_t off;
        const uint8_t *base;
        std::vector<uint8_t> staged;

        surf = (NvBufSurface *)gst_mini_object_get_qdata(
            GST_MINI_OBJECT(inbuf), g_quark_from_static_string("nvbufsurface"));
        if (!surf || !surf->surfaceList || surf->numFilled < 1)
            return false;
        sp = &surf->surfaceList[0];
        w = sp->planeParams.width[0] ? (int)sp->planeParams.width[0] : (int)sp->width;
        h = sp->planeParams.height[0] ? (int)sp->planeParams.height[0] : (int)sp->height;
        pitch = sp->planeParams.pitch[0] ? (int)sp->planeParams.pitch[0]
                                         : (sp->pitch ? (int)sp->pitch : w);
        off = sp->planeParams.offset[0];
        if (sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA ||
            sp->colorFormat == NVBUF_COLOR_FORMAT_BGRx)
            bpp = 4;
        else if (sp->planeParams.bytesPerPix[0] > 1)
            bpp = (int)sp->planeParams.bytesPerPix[0];
        else
            bpp = 1;
        if (w < 1 || h < 1 || pitch < 1 || !sp->dataPtr)
            return false;
        if (surf->memType == NVBUF_MEM_CUDA_DEVICE) {
            size_t bytes = (size_t)pitch * (size_t)h;
            staged.resize(bytes);
            if (copy_device_plane(staged.data(), (uint8_t *)sp->dataPtr + off, bytes,
                                  (int)surf->gpuId) != 0)
                return false;
            base = staged.data();
        }
        else {
            base = (const uint8_t *)sp->dataPtr + off;
        }
        *width = w;
        *column = brightest_column(base, w, h, pitch, bpp);
        return true;
    }

    bool read_video_frame(GstBuffer *inbuf, int *column, int *width)
    {
        GstVideoMeta *meta;
        GstVideoInfo info;
        GstVideoFrame frame;
        int bpp;

        meta = gst_buffer_get_video_meta(inbuf);
        if (!meta)
            return false;
        gst_video_info_set_format(&info, meta->format, meta->width, meta->height);
        if (!gst_video_frame_map(&frame, &info, inbuf, GST_MAP_READ))
            return false;
        if (GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_RGBA ||
            GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_BGRx)
            bpp = 4;
        else
            bpp = 1;
        *width = GST_VIDEO_FRAME_WIDTH(&frame);
        *column = brightest_column((const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), *width,
                                   GST_VIDEO_FRAME_HEIGHT(&frame),
                                   GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), bpp);
        gst_video_frame_unmap(&frame);
        return *width > 0;
    }

    BufferResult orient(GstBuffer *inbuf)
    {
        NvDsBatchMeta *batch;
        NvDsFrameMeta *frame;
        NvDsUserMeta *user;
        NvDsDisplayMeta *display;
        CanResult *res;
        int column = 0;
        int width = 0;
        float yaw;

        if (!config_ok_ || !inbuf)
            return BufferResult::Buffer_Error;
        batch = gst_buffer_get_nvds_batch_meta(inbuf);
        if (!batch || !batch->frame_meta_list || !batch->frame_meta_list->data)
            return BufferResult::Buffer_Error;
        if (!read_surface(inbuf, &column, &width) && !read_video_frame(inbuf, &column, &width))
            return BufferResult::Buffer_Error;
        if (width < 1)
            return BufferResult::Buffer_Error;
        yaw = (((float)column + 0.5f) / (float)width - center_) * 360.f * can_width_;

        frame = (NvDsFrameMeta *)batch->frame_meta_list->data;
        user = nvds_acquire_user_meta_from_pool(batch);
        res = (CanResult *)g_malloc(sizeof(CanResult));
        res->rotation = yaw;
        user->user_meta_data = res;
        user->base_meta.meta_type = kCanResultMeta;
        user->base_meta.copy_func = can_result_copy;
        user->base_meta.release_func = can_result_release;
        nvds_add_user_meta_to_frame(frame, user);

        display = nvds_acquire_display_meta_from_pool(batch);
        display->num_labels = 1;
        display->text_params[0].display_text = g_strdup_printf("yaw: %.03f", yaw);
        display->text_params[0].x_offset = 0;
        display->text_params[0].y_offset = 40;
        display->text_params[0].font_params.font_name = (char *)"Serif";
        display->text_params[0].font_params.font_size = 10;
        display->text_params[0].font_params.font_color.red = 1.f;
        display->text_params[0].font_params.font_color.green = 1.f;
        display->text_params[0].font_params.font_color.blue = 1.f;
        display->text_params[0].font_params.font_color.alpha = 1.f;
        display->text_params[0].set_bg_clr = 1;
        nvds_add_display_meta_to_frame(frame, display);
        return BufferResult::Buffer_Ok;
    }

    BufferResult result_;
    std::string mode_;
    bool mode_explicit_;
    bool config_ok_;
    float center_;
    float can_width_;
    guint gpu_id_;
    GstCaps *in_caps_;
    GstCaps *out_caps_;
    GstBuffer *held_;
    GstBaseTransform *element_ = nullptr;
    GstBuffer *async_buffer_ = nullptr;
    std::string throw_op_;
};

extern "C" EXPORT IDSCustomLibrary *CreateCustomAlgoCtx(GObject *object)
{
    const char *fault = getenv("MAINSTREAM_TEST_CXX_FAULT");
    if (fault && strcmp(fault, "create_throw_std") == 0)
        throw std::runtime_error("create boom");
    if (fault && strcmp(fault, "create_throw_int") == 0)
        throw 99;
    g_factory_obj = object;
    g_factory_was_element = (object && GST_IS_ELEMENT(object)) ? 1 : 0;
    return new IdsLibrary();
}
