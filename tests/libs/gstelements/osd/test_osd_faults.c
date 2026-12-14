/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsosd and osd_text:
 * plugin module registration, FreeType/Fontconfig failure & MONO/negative-pitch/
 * empty-ink/OOM paths, cache overflow OOM, rotated zero-size rect, NULL meta list
 * entries, BGRx/NV12 GPU host paths & g_malloc failures, trace files with NULL
 * frame & empty-memory buffer, invalid property IDs, and finalize scratch warning.
 */
#include "gstnvdsosd.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "osd_text.h"
#ifdef HAVE_NVLL_OSD_HIP
#include "osd_gpu.h"
#endif

#include <dlfcn.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef OSD_HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif
#ifdef OSD_HAVE_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_calloc_at = 0;
static gsize g_fail_gmalloc_sz = 0;
static int g_fail_strftime = 0;
static int g_fail_acquire = 0;
static int g_fail_layout = 0;
#ifdef OSD_HAVE_FREETYPE
static int g_fail_ft_init = 0;
static int g_fail_ft_size = 0;
static int g_ft_load_mode = 0; /* 1=all fail/empty ink, 2=mixed LCD/MONO/neg-pitch/wide */
static int g_ft_load_seq = 0;
static unsigned char g_mono_buf[64 * 48];
static FT_Bitmap g_saved_bm;
static int g_have_saved_bm = 0;
#endif
#ifdef OSD_HAVE_FONTCONFIG
static int g_fail_fc_parse = 0;
static int g_empty_fc_family = 0;
#endif
#ifdef HAVE_NVLL_OSD_HIP
static int g_hide_gpu = 0;
static int g_fail_gpu_draw_rgba = 0;
static int g_fail_blur_clear = 0;
#endif

void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc_at > 0 && --g_fail_calloc_at == 0)
        return NULL;
    return __real_calloc(nmemb, size);
}

gpointer __real_g_malloc(gsize n_bytes);
gpointer __wrap_g_malloc(gsize n_bytes)
{
    if (g_fail_gmalloc_sz > 0 && n_bytes == g_fail_gmalloc_sz) {
        g_fail_gmalloc_sz = 0;
        return NULL;
    }
    return __real_g_malloc(n_bytes);
}

size_t __real_strftime(char *s, size_t max, const char *format, const struct tm *tm);
size_t __wrap_strftime(char *s, size_t max, const char *format, const struct tm *tm)
{
    if (g_fail_strftime) {
        g_fail_strftime = 0;
        return 0;
    }
    return __real_strftime(s, max, format, tm);
}

const OsdTextAtlas *__real_osd_text_atlas_acquire(unsigned font_size, const char *font_name);
const OsdTextAtlas *__wrap_osd_text_atlas_acquire(unsigned font_size, const char *font_name)
{
    if (g_fail_acquire) {
        g_fail_acquire = 0;
        return NULL;
    }
    return __real_osd_text_atlas_acquire(font_size, font_name);
}

int __real_osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                                 int cap);
int __wrap_osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                                 int cap)
{
    if (g_fail_layout) {
        g_fail_layout = 0;
        return -1;
    }
    return __real_osd_text_layout_atlas(atlas, t, out, cap);
}

#ifdef OSD_HAVE_FREETYPE
FT_Error __real_FT_Init_FreeType(FT_Library *alibrary);
FT_Error __wrap_FT_Init_FreeType(FT_Library *alibrary)
{
    if (g_fail_ft_init)
        return 1;
    return __real_FT_Init_FreeType(alibrary);
}

FT_Error __real_FT_Set_Pixel_Sizes(FT_Face face, FT_UInt w, FT_UInt h);
FT_Error __wrap_FT_Set_Pixel_Sizes(FT_Face face, FT_UInt w, FT_UInt h)
{
    if (g_fail_ft_size) {
        g_fail_ft_size = 0;
        return 1;
    }
    return __real_FT_Set_Pixel_Sizes(face, w, h);
}

FT_Error __real_FT_Load_Char(FT_Face face, FT_ULong char_code, FT_Int32 load_flags);
FT_Error __wrap_FT_Load_Char(FT_Face face, FT_ULong char_code, FT_Int32 load_flags)
{
    if (g_have_saved_bm) {
        face->glyph->bitmap = g_saved_bm;
        g_have_saved_bm = 0;
    }
    if (g_ft_load_mode == 1)
        return 1; /* every char fails -> atlas_has_ink == 0 -> 346, 369, 410 */
    FT_Error err = __real_FT_Load_Char(face, char_code, load_flags);
    if (err != 0 || g_ft_load_mode != 2)
        return err;
    int seq = g_ft_load_seq++;
    if (seq == 0)
        return 1; /* 369 */
    if (seq == 1) {
        face->glyph->bitmap.pixel_mode = FT_PIXEL_MODE_LCD; /* 372 */
        return 0;
    }
    if (seq == 2) {
        /* MONO bitmap with negative pitch and width/rows > cell -> hits 381, 390, 395, 400-401. */
        g_saved_bm = face->glyph->bitmap;
        g_have_saved_bm = 1;
        memset(g_mono_buf, 0xaa, sizeof g_mono_buf);
        face->glyph->bitmap.pixel_mode = FT_PIXEL_MODE_MONO;
        face->glyph->bitmap.width = 48;
        face->glyph->bitmap.rows = 48;
        face->glyph->bitmap.pitch = -6;
        face->glyph->bitmap.buffer = g_mono_buf;
    }
    return 0;
}
#endif

#ifdef OSD_HAVE_FONTCONFIG
FcPattern *__real_FcNameParse(const FcChar8 *name);
FcPattern *__wrap_FcNameParse(const FcChar8 *name)
{
    if (g_fail_fc_parse)
        return NULL;
    return __real_FcNameParse(name);
}

FcResult __real_FcPatternGetString(const FcPattern *p, const char *object, int n, FcChar8 **s);
FcResult __wrap_FcPatternGetString(const FcPattern *p, const char *object, int n, FcChar8 **s)
{
    if (g_empty_fc_family && object && strcmp(object, FC_FAMILY) == 0) {
        g_empty_fc_family = 0;
        *s = (FcChar8 *)"";
        return FcResultMatch;
    }
    return __real_FcPatternGetString(p, object, n, s);
}
#endif

#ifdef HAVE_NVLL_OSD_HIP
int __real_osd_gpu_available(void);
int __wrap_osd_gpu_available(void)
{
    if (g_hide_gpu)
        return 0;
    return __real_osd_gpu_available();
}

int __real_osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt);
int __wrap_osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    if (g_fail_gpu_draw_rgba) {
        g_fail_gpu_draw_rgba = 0;
        return -1;
    }
    return __real_osd_gpu_draw_rgba(rgba, w, h, stride, gpu_id, rects, n, texts, nt);
}

int __real_osd_gpu_blur_scratch_clear(OsdGpuBlurScratch *scratch);
int __wrap_osd_gpu_blur_scratch_clear(OsdGpuBlurScratch *scratch)
{
    if (g_fail_blur_clear) {
        g_fail_blur_clear = 0;
        return -1;
    }
    return __real_osd_gpu_blur_scratch_clear(scratch);
}
#endif

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void *(*desc)(void) = (void *(*)(void))dlsym(dl, "gst_plugin_nvdsosd_get_desc");
            if (desc)
                (void)desc();
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsosd_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvdsosd_register succeeded in child");
}

#ifdef OSD_HAVE_FREETYPE
static void test_ft_init_failure_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for FT_Init_FreeType fail");
    if (pid == 0) {
        g_fail_ft_init = 1;
        int ok = (osd_text_have_freetype() == 0);
        OsdTextAtlas a;
        ok = ok && (osd_text_atlas_build(12, "Sans", &a) == 0 && a.raster == 0);
        osd_text_atlas_free(&a);
        exit(ok ? 0 : 1);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "FT_Init_FreeType failure covered in child");
}
#endif

static void test_osd_text_faults(void)
{
    OsdTextAtlas a;

#ifdef OSD_HAVE_FREETYPE
    test_ft_init_failure_child();
    CHECK(osd_text_have_freetype() == 1, "FreeType available");

#ifdef OSD_HAVE_FONTCONFIG
    /* Fontconfig returning empty family -> family_ok returns 0 (253). */
    g_empty_fc_family = 1;
    CHECK(osd_text_atlas_build(12, "Sans", &a) == 0, "empty FC_FAMILY falls back cleanly");
    osd_text_atlas_free(&a);

    /* FcNameParse NULL -> falls back to hardcoded_font (mono/sans/serif: 278, 280, 282). */
    g_fail_fc_parse = 1;
    const char *names[3] = {"mono", "sans", "serif"};
    for (int i = 0; i < 3; i++) {
        CHECK(osd_text_atlas_build(12, names[i], &a) == 0, "hardcoded_font fallback");
        osd_text_atlas_free(&a);
    }
    g_fail_fc_parse = 0;
#endif

    /* FT_Set_Pixel_Sizes failure (360-361). */
    g_fail_ft_size = 1;
    CHECK(osd_text_atlas_build(12, "Sans", &a) == 0 && a.raster == 0, "FT_Set_Pixel_Sizes fail");
    osd_text_atlas_free(&a);

    /* FT_Load_Char fails all glyphs -> atlas_has_ink == 0 (346, 369, 410). */
    g_ft_load_mode = 1;
    CHECK(osd_text_atlas_build(12, "Sans", &a) == 0 && a.raster == 0, "empty ink fallback");
    osd_text_atlas_free(&a);

    /* FT_Load_Char mixed: error (369), LCD skip (372), MONO + neg pitch + wide (390, 395,
     * 400-401). */
    g_ft_load_mode = 2;
    g_ft_load_seq = 0;
    CHECK(osd_text_atlas_build(12, "Sans", &a) == 0, "MONO + negative pitch + wide raster");
    osd_text_atlas_free(&a);
    g_ft_load_mode = 0;
#endif

    /* OOM paths in osd_text_atlas_build (445) & osd_text_atlas_acquire (526, 528-529, 535). */
    osd_text_cache_reset();
    g_fail_calloc_at = 1;
    CHECK(osd_text_atlas_build(12, "builtin", &a) != 0, "atlas_build calloc OOM");
    g_fail_calloc_at = 1;
    CHECK(osd_text_atlas_acquire(12, "builtin") == NULL, "fixed slot build OOM (535)");

    /* Fill all 32 fixed slots, then fail overflow entry calloc (526) & overflow atlas build
     * (528-529). */
    for (unsigned sz = 10; sz < 42; sz++)
        CHECK(osd_text_atlas_acquire(sz, "builtin") != NULL, "fill fixed slot");
    g_fail_calloc_at = 1;
    CHECK(osd_text_atlas_acquire(100, "builtin") == NULL, "overflow entry calloc OOM (526)");
    g_fail_calloc_at = 2;
    CHECK(osd_text_atlas_acquire(101, "builtin") == NULL, "overflow atlas calloc OOM (528-529)");

    /* osd_text_layout acquire failure (634) & osd_text_draw_rgba heap OOM (687) / acquire fail
     * (697-698). Because osd_text_layout and osd_text_draw_rgba live in the same TU as
     * osd_text_atlas_acquire, trigger acquire failure via wrapped calloc after cache reset. */
    osd_text_cache_reset();
    OsdTextSpec sp = {0};
    sp.text = "A";
    sp.font_size = 12;
    sp.a = 1.f;
    g_fail_calloc_at = 1;
    CHECK(osd_text_layout(&sp, NULL, 1) < 0, "osd_text_layout acquire fail (634)");

    unsigned char rgba[16 * 16 * 4] = {0};
    OsdTextSpec many[65];
    for (int i = 0; i < 65; i++)
        many[i] = sp;
    g_fail_calloc_at = 1;
    CHECK(osd_text_draw_rgba(rgba, 16, 16, 64, many, 65) < 0, "draw_rgba heap OOM (687)");
    g_fail_calloc_at = 1;
    CHECK(osd_text_draw_rgba(rgba, 16, 16, 64, &sp, 1) < 0, "draw_rgba acquire fail (697-698)");

    osd_text_cache_reset();
}

static GstBuffer *make_video_buf(const char *caps_str, gsize sz)
{
    (void)caps_str;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, sz, NULL);
    GstMapInfo m;
    if (gst_buffer_map(buf, &m, GST_MAP_WRITE)) {
        memset(m.data, 0x20, m.size);
        gst_buffer_unmap(buf, &m);
    }
    return buf;
}

static void safe_batch_release(gpointer data, gpointer user_data)
{
    NvDsBatchMeta *bm = (NvDsBatchMeta *)data;
    if (bm) {
        bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, NULL);
        for (GList *l = bm->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
            fm->obj_meta_list = g_list_remove_all(fm->obj_meta_list, NULL);
            fm->display_meta_list = g_list_remove_all(fm->display_meta_list, NULL);
        }
    }
    nvds_batch_meta_release_func(data, user_data);
}

static void attach_edge_batch(GstBuffer *buf, gboolean include_nulls)
{
    NvDsBatchMeta *bm = nvds_create_batch_meta(2);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    nvds_add_frame_meta_to_batch(bm, fm);

    /* Object 1: zero-width rotated rect (299) + display_text. */
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(bm);
    o->rect_params.left = 4;
    o->rect_params.top = 4;
    o->rect_params.width = 0;
    o->rect_params.height = 10;
    o->rect_params.rotation_angle = 15.f;
    o->rect_params.border_width = 1;
    o->rect_params.border_color = (NvOSD_ColorParams){1, 0, 0, 1};
    o->text_params.display_text = g_strdup("Hi");
    o->text_params.x_offset = 2;
    o->text_params.y_offset = 2;
    o->text_params.font_params.font_size = 12;
    o->text_params.font_params.font_color = (NvOSD_ColorParams){1, 1, 1, 1};
    nvds_add_obj_meta_to_frame(fm, o, NULL);

    /* Display meta with num_rects > MAX (839), num_labels > MAX (890), NULL display_text (896),
     * and one valid circle (1389). */
    NvDsDisplayMeta *dm = nvds_acquire_display_meta_from_pool(bm);
    dm->num_rects = MAX_ELEMENTS_IN_DISPLAY_META + 2;
    dm->rect_params[0].left = 2;
    dm->rect_params[0].top = 2;
    dm->rect_params[0].width = 8;
    dm->rect_params[0].height = 8;
    dm->rect_params[0].border_width = 1;
    dm->rect_params[0].border_color = (NvOSD_ColorParams){0, 1, 0, 1};
    dm->num_labels = MAX_ELEMENTS_IN_DISPLAY_META + 2;
    dm->text_params[0].display_text = g_strdup("Lbl");
    dm->text_params[0].font_params.font_size = 12;
    dm->text_params[0].font_params.font_color = (NvOSD_ColorParams){1, 1, 0, 1};
    dm->text_params[1].display_text = NULL;
    dm->num_circles = 1;
    dm->circle_params[0].xc = 12;
    dm->circle_params[0].yc = 12;
    dm->circle_params[0].radius = 4;
    dm->circle_params[0].circle_color = (NvOSD_ColorParams){0, 0, 1, 1};
    nvds_add_display_meta_to_frame(fm, dm);

    if (include_nulls) {
        bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, NULL);
        fm->obj_meta_list = g_list_prepend(fm->obj_meta_list, NULL);
        fm->display_meta_list = g_list_prepend(fm->display_meta_list, NULL);
    }

    gst_buffer_add_nvds_meta(buf, bm, NULL, include_nulls ? NULL : nvds_batch_meta_copy_func,
                             include_nulls ? safe_batch_release : nvds_batch_meta_release_func);
}

static void strip_null_nodes(GstBuffer *buf)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    if (!bm)
        return;
    bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, NULL);
    for (GList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        fm->obj_meta_list = g_list_remove_all(fm->obj_meta_list, NULL);
        fm->display_meta_list = g_list_remove_all(fm->display_meta_list, NULL);
    }
}

static void test_element_faults(void)
{
    /* Invalid property IDs (1853-1854, 1901-1902) + finalize blur scratch clear warning (1917). */
    GstElement *el = gst_element_factory_make("nvdsosd", "osd-props");
    CHECK(el != NULL, "create nvdsosd");
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);
#ifdef HAVE_NVLL_OSD_HIP
    g_fail_blur_clear = 1;
#endif
    gst_object_unref(el);

    /* CPU mode harness with RGBA: draw_text_spec acquire fail (628), layout fail (643),
     * NULL list entries (717, 722, 730, 1010, 1045, 1054, 1114, 1139), trace env vars
     * (1093, 1103, 1114, 1139). */
    char trace1[] = "/tmp/osd_trace1_XXXXXX";
    char trace2[] = "/tmp/osd_trace2_XXXXXX";
    int fd1 = mkstemp(trace1), fd2 = mkstemp(trace2);
    if (fd1 >= 0)
        close(fd1);
    if (fd2 >= 0)
        close(fd2);
    setenv("PARALLEL_INFERENCE_TRACE_PATH", trace1, 1);
    setenv("BODYPOSE_3D_TRACE_PATH", trace2, 1);

    {
        GstHarness *h = gst_harness_new("nvdsosd");
        g_object_set(h->element, "process-mode", 0, "display-mask", TRUE, "display-clock", TRUE,
                     NULL);
        gst_harness_set_src_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=1/1");

        GstBuffer *b = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b, TRUE);
        g_fail_acquire = 1;
        GstBuffer *out = gst_harness_push_and_pull(h, b);
        CHECK(out != NULL, "CPU RGBA push with acquire fail & NULL list entries");
        strip_null_nodes(out);
        gst_buffer_unref(out);

        GstBuffer *b2 = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b2, FALSE);
        g_fail_layout = 1;
        out = gst_harness_push_and_pull(h, b2);
        CHECK(out != NULL, "CPU RGBA push with layout fail");
        gst_buffer_unref(out);
        gst_harness_teardown(h);
    }

    unsetenv("PARALLEL_INFERENCE_TRACE_PATH");
    unsetenv("BODYPOSE_3D_TRACE_PATH");
    unlink(trace1);
    unlink(trace2);

#ifdef HAVE_NVLL_OSD_HIP
    /* GPU host mode: BGRx draw (949-981), BGRx g_malloc fail (953-954), NV12 g_malloc fail
     * (986-987), clock strftime fail (687), draw_from_batch_gpu failure warning (1232-1233),
     * and !osd_gpu_available fallback warning (1237, 1239), plus NULL list entries in GPU
     * collectors (829, 836, 839, 856, 887, 890, 896). */
    if (__real_osd_gpu_available()) {
        /* BGRx */
        GstHarness *h = gst_harness_new("nvdsosd");
        g_object_set(h->element, "process-mode", 1, "display-clock", TRUE, NULL);
        gst_harness_set_src_caps_str(h, "video/x-raw,format=BGRx,width=32,height=32,framerate=1/1");

        GstBuffer *b = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b, TRUE);
        g_fail_strftime = 1;
        GstBuffer *out = gst_harness_push_and_pull(h, b);
        CHECK(out != NULL, "GPU BGRx draw succeeded");
        strip_null_nodes(out);
        gst_buffer_unref(out);

        /* BGRx g_malloc fail (941-942) -> falls back to CPU. */
        GstBuffer *b2m = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b2m, FALSE);
        g_fail_gmalloc_sz = 32 * 32 * 4;
        out = gst_harness_push_and_pull(h, b2m);
        g_fail_gmalloc_sz = 0;
        CHECK(out != NULL, "GPU BGRx g_malloc failure falls back to CPU");
        gst_buffer_unref(out);

        /* BGRx osd_gpu_draw_rgba fail -> falls back to CPU & logs warning (1232-1233). */
        GstBuffer *b2 = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b2, FALSE);
        g_fail_gpu_draw_rgba = 1;
        out = gst_harness_push_and_pull(h, b2);
        CHECK(out != NULL, "GPU BGRx draw failure falls back to CPU");
        gst_buffer_unref(out);
        gst_harness_teardown(h);

        /* NV12 GPU host draw (735-783, 971-984) + NV12 g_malloc fail (974-975). */
        h = gst_harness_new("nvdsosd");
        g_object_set(h->element, "process-mode", 1, NULL);
        gst_harness_set_src_caps_str(h, "video/x-raw,format=NV12,width=32,height=32,framerate=1/1");
        GstBuffer *bnv = make_video_buf(NULL, 32 * 32 * 3 / 2);
        /* Set top half Y=0 (negative clamp < 0) and bottom half Y=255 (positive clamp > 255)
         * with U=255, V=255 so clampu8_local hits both 735 and 737. */
        GstMapInfo nvm;
        if (gst_buffer_map(bnv, &nvm, GST_MAP_WRITE)) {
            memset(nvm.data, 0, 32 * 16);
            memset(nvm.data + 32 * 16, 255, 32 * 16);
            memset(nvm.data + 32 * 32, 255, 32 * 32 / 2);
            gst_buffer_unmap(bnv, &nvm);
        }
        attach_edge_batch(bnv, FALSE);
        out = gst_harness_push_and_pull(h, bnv);
        CHECK(out != NULL, "GPU NV12 draw succeeded");
        gst_buffer_unref(out);

        GstBuffer *bnvm = make_video_buf(NULL, 32 * 32 * 3 / 2);
        attach_edge_batch(bnvm, FALSE);
        g_fail_gmalloc_sz = 32 * 32 * 4;
        out = gst_harness_push_and_pull(h, bnvm);
        g_fail_gmalloc_sz = 0;
        CHECK(out != NULL, "GPU NV12 g_malloc failure falls back to CPU");
        gst_buffer_unref(out);
        gst_harness_teardown(h);

        /* !osd_gpu_available in MODE_GPU -> logs no HIP device fallback (1237, 1239). */
        h = gst_harness_new("nvdsosd");
        g_object_set(h->element, "process-mode", 1, NULL);
        gst_harness_set_src_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=1/1");
        g_hide_gpu = 1;
        GstBuffer *b3 = make_video_buf(NULL, 32 * 32 * 4);
        attach_edge_batch(b3, FALSE);
        out = gst_harness_push_and_pull(h, b3);
        g_hide_gpu = 0;
        CHECK(out != NULL, "MODE_GPU without HIP device falls back to CPU");
        gst_buffer_unref(out);
        gst_harness_teardown(h);
    }
#endif
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");

    test_osd_text_faults();
    test_element_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("osd faults ok\n");
    return 0;
}
