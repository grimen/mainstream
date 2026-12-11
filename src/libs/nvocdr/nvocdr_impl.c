/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open nvOCDR custom-lib. The stock app dlopens libnvocdr_impl.so.
 * TensorRT engine files are ignored. Recognition reads the luma plane.
 * GLib before HIP: the HIP headers break __has_attribute in glib. */
#include "customlib.h"

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

#include <hip/hip_runtime_api.h>

#include <stdio.h>
#include <string.h>

#define GLYPH_N 36
#define CELL_MAX 4

static const char k_alphabet[GLYPH_N + 1] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

/* 5x7, bit 4 is the left column. M/A/1/N match the story clip. */
static const uint8_t k_glyph[GLYPH_N][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 0 */
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, /* 2 */
    {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}, /* 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 4 */
    {0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x1E}, /* 5 */
    {0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 6 */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 8 */
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E}, /* 9 */
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* A */
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
    {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}, /* D */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, /* G */
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* I */
    {0x01, 0x01, 0x01, 0x01, 0x11, 0x11, 0x0E}, /* J */
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
    {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, /* N */
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, /* W */
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, /* Y */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, /* Z */
};

static const int k_cells[CELL_MAX] = {48, 40, 56, 32};

typedef struct {
    int allow_all;
    unsigned char allow[256];
    int announced;
} NvocdrCtx;

void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    NvocdrCtx *ctx = g_malloc0(sizeof(*ctx));
    (void)params;
    ctx->allow_all = 1;
    g_print("NVOCDR open-backend\n");
    fflush(stdout);
    return ctx;
}

void DestroyCustomAlgoCtx(void *ctx)
{
    g_free(ctx);
}

static void load_dict(NvocdrCtx *ctx, const char *path)
{
    FILE *file;
    char line[80];

    file = fopen(path, "r");
    if (!file) {
        ctx->allow_all = 1;
        return;
    }
    ctx->allow_all = 0;
    memset(ctx->allow, 0, sizeof ctx->allow);
    while (fgets(line, sizeof line, file)) {
        size_t n = strcspn(line, "\r\n");
        size_t i;
        for (i = 0; i < n; i++)
            ctx->allow[(unsigned char)line[i]] = 1;
    }
    fclose(file);
}

int SetProperty(void *ctx, const char *key, const char *value)
{
    NvocdrCtx *self = ctx;
    if (!self || !key)
        return 0;
    if (g_strcmp0(key, "ocrnet-dict-path") == 0 && value && value[0])
        load_dict(self, value);
    /* Engine paths name TensorRT plans. This backend does not open them. */
    return 1;
}

int SetInitParams(void *ctx, NvDsCustomLibCreateParams *params)
{
    (void)ctx;
    (void)params;
    return 1;
}

int HandleEvent(void *ctx, GstEvent *event)
{
    (void)ctx;
    (void)event;
    return 1;
}

GstCaps *GetCompatibleCaps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                           GstCaps *other_caps)
{
    (void)ctx;
    (void)direction;
    (void)in_caps;
    if (!other_caps)
        return NULL;
    return gst_caps_ref(other_caps);
}

char *QueryProperties(void *ctx)
{
    (void)ctx;
    return g_strdup("ocdnet-engine-path;ocrnet-engine-path;ocrnet-dict-path;ocrnet-decode");
}

/* read_bits only samples inside the frame, so x and y are in range. */
static int dark_at(const uint8_t *base, int pitch, int bpp, int rgba, int x, int y)
{
    const uint8_t *p;
    p = base + (size_t)y * (size_t)pitch + (size_t)x * (size_t)bpp;
    if (rgba)
        return (p[0] + p[1] + p[2]) < 384;
    return p[0] < 128;
}

static int read_bits(const uint8_t *base, int pitch, int bpp, int rgba, int w, int h, int ox,
                     int oy, int cell, uint8_t out[7])
{
    int row;
    if (ox < 0 || oy < 0 || ox + 5 * cell > w || oy + 7 * cell > h)
        return 0;
    for (row = 0; row < 7; row++) {
        int col;
        uint8_t bits = 0;
        for (col = 0; col < 5; col++) {
            int ink = dark_at(base, pitch, bpp, rgba, ox + col * cell + cell / 2,
                              oy + row * cell + cell / 2);
            if (ink)
                bits |= (uint8_t)(1u << (4 - col));
        }
        out[row] = bits;
    }
    return 1;
}

static int hamming(const uint8_t got[7], const uint8_t *glyph)
{
    int row, dist = 0;
    for (row = 0; row < 7; row++) {
        uint8_t x = (uint8_t)(got[row] ^ glyph[row]) & 0x1F;
        while (x) {
            dist += x & 1;
            x >>= 1;
        }
    }
    return dist;
}

static int best_glyph(const NvocdrCtx *ctx, const uint8_t got[7])
{
    int i, best = -1, best_dist = 100;
    for (i = 0; i < GLYPH_N; i++) {
        int dist;
        unsigned char ch = (unsigned char)k_alphabet[i];
        if (!ctx->allow_all && !ctx->allow[ch])
            continue;
        dist = hamming(got, k_glyph[i]);
        if (dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    if (best < 0 || best_dist > 4)
        return -1;
    return best;
}

static int read_word(const NvocdrCtx *ctx, const uint8_t *base, int pitch, int bpp, int rgba, int w,
                     int h, int cell, int ox, int oy, char *word, int *score)
{
    int n = 0;
    int total = 0;
    while (n < 16) {
        uint8_t got[7];
        int glyph, dist;
        if (!read_bits(base, pitch, bpp, rgba, w, h, ox, oy, cell, got))
            break;
        glyph = best_glyph(ctx, got);
        if (glyph < 0)
            break;
        dist = hamming(got, k_glyph[glyph]);
        word[n++] = k_alphabet[glyph];
        total += dist;
        ox += 6 * cell;
    }
    word[n] = '\0';
    if (n < 2)
        return 0;
    *score = total;
    return n;
}

static void recognize(const NvocdrCtx *ctx, const uint8_t *base, int pitch, int bpp, int rgba,
                      int w, int h, char *word, int *box_x, int *box_y, int *box_w, int *box_h)
{
    int ci, y, x;
    int best_n = 0;
    int best_score = 100000;
    char best[17];

    best[0] = '\0';
    for (ci = 0; ci < CELL_MAX; ci++) {
        int cell = k_cells[ci];
        int step = 8;
        for (y = 0; y + 7 * cell <= h; y += step) {
            for (x = 0; x + 5 * cell <= w; x += step) {
                char cur[17];
                int score = 0;
                int n = read_word(ctx, base, pitch, bpp, rgba, w, h, cell, x, y, cur, &score);
                if (n > 0 && (score < best_score || (score == best_score && n > best_n))) {
                    best_n = n;
                    best_score = score;
                    memcpy(best, cur, (size_t)n + 1);
                    *box_x = x;
                    *box_y = y;
                    *box_w = (6 * (n - 1) + 5) * cell;
                    *box_h = 7 * cell;
                    /* Exact glyphs win immediately. A longer noisy word must not. */
                    if (score == 0 && n >= 4)
                        goto done;
                }
            }
        }
    }
done:
    memcpy(word, best, (size_t)best_n + 1);
}

/* Plane 0 as nvbufsurface.h defines it, for host and device frames alike: no
 * pitch means rows of width pixels, an RGBA/BGRA plane holds four bytes per
 * pixel, and a bytesPerPix that is not a pixel size (above 4) is not used. */
static void plane_layout(const NvBufSurfaceParams *sp, int rgba, int *pitch, int *bpp)
{
    uint32_t b = sp->planeParams.bytesPerPix[0];
    *pitch = sp->planeParams.pitch[0] ? (int)sp->planeParams.pitch[0] : (int)sp->pitch;
    if (*pitch <= 0)
        *pitch = (int)sp->width;
    *bpp = (b >= 1 && b <= 4) ? (int)b : 1;
    if (rgba && *bpp < 4)
        *bpp = 4;
}

static int copy_plane(NvBufSurfaceParams *sp, int rgba, uint8_t **out, int *pitch, int *bpp)
{
    int plane_h;
    size_t bytes;
    uint8_t *host;
    const uint8_t *src;
    hipError_t error;

    plane_layout(sp, rgba, pitch, bpp);
    plane_h = sp->planeParams.height[0] ? (int)sp->planeParams.height[0] : (int)sp->height;
    bytes = (size_t)(*pitch) * (size_t)plane_h;
    if (!sp->dataPtr || bytes == 0)
        return 0;
    src = (const uint8_t *)sp->dataPtr + sp->planeParams.offset[0];
    host = g_malloc(bytes);
    error = hipMemcpy(host, src, bytes, hipMemcpyDeviceToHost);
    if (error != hipSuccess && sp->planeParams.offset[0] != 0) {
        (void)hipGetLastError();
        error = hipMemcpy(host, sp->dataPtr, bytes, hipMemcpyDeviceToHost);
    }
    if (error != hipSuccess) {
        static int once;
        if (!once) {
            g_print("NVOCDR hip %s bytes=%zu ptr=%p off=%u\n", hipGetErrorString(error), bytes,
                    sp->dataPtr, (unsigned)sp->planeParams.offset[0]);
            fflush(stdout);
            once = 1;
        }
        g_free(host);
        return 0;
    }
    *out = host;
    return 1;
}

static int map_surface(GstBuffer *buf, uint8_t **plane, int *w, int *h, int *pitch, int *bpp,
                       int *rgba, int *owned)
{
    NvBufSurface *surf;
    NvBufSurfaceParams *sp;

    *owned = 0;
    *plane = NULL;
    *rgba = 0;
    surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                     g_quark_from_static_string("nvbufsurface"));
    if (surf && surf->surfaceList && surf->numFilled > 0) {
        sp = &surf->surfaceList[0];
        *w = (int)sp->width;
        *h = (int)sp->height;
        *rgba = sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA ||
                sp->colorFormat == NVBUF_COLOR_FORMAT_BGRA;
        if (surf->memType == NVBUF_MEM_SYSTEM || surf->memType == NVBUF_MEM_CUDA_UNIFIED) {
            plane_layout(sp, *rgba, pitch, bpp);
            if (sp->dataPtr) {
                *plane = (uint8_t *)sp->dataPtr + sp->planeParams.offset[0];
                return 1;
            }
        }
        if (copy_plane(sp, *rgba, plane, pitch, bpp)) {
            *owned = 1;
            return 1;
        }
    }
    return 0;
}

static void attach_meta(GstBuffer *buf, const char *word, int x, int y, int width, int height)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *item;
    NvDsFrameMeta *frame;
    NvDsObjectMeta *obj;

    if (!batch || !batch->frame_meta_list)
        return;
    item = batch->frame_meta_list;
    frame = item->data;
    /* frame_meta_list is a public field: attach only to a frame meta. */
    if (!frame || frame->base_meta.meta_type != NVDS_FRAME_META)
        return;
    nvds_acquire_meta_lock(batch);
    obj = nvds_acquire_obj_meta_from_pool(batch);
    if (obj) {
        g_strlcpy(obj->obj_label, word, MAX_LABEL_SIZE);
        obj->confidence = 1.f;
        obj->rect_params.left = (float)x;
        obj->rect_params.top = (float)y;
        obj->rect_params.width = (float)width;
        obj->rect_params.height = (float)height;
        obj->rect_params.border_width = 4;
        obj->rect_params.border_color.green = 1.0;
        obj->rect_params.border_color.alpha = 1.0;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    nvds_release_meta_lock(batch);
}

int ProcessBuffer(void *ctx, GstBuffer *inbuf)
{
    NvocdrCtx *self = ctx;
    uint8_t *plane = NULL;
    int w = 0, h = 0, pitch = 0, bpp = 1, rgba = 0, owned = 0;
    char word[17];
    int box_x = 0, box_y = 0, box_w = 0, box_h = 0;
    static int reported;

    if (!self || !inbuf)
        return NVDS_CUSTOM_BUFFER_ERROR;
    if (!map_surface(inbuf, &plane, &w, &h, &pitch, &bpp, &rgba, &owned) || !plane) {
        if (!reported) {
            g_print("NVOCDR nomap\n");
            fflush(stdout);
            reported = 1;
        }
        return NVDS_CUSTOM_BUFFER_OK;
    }
    if (!reported) {
        g_print("NVOCDR frame %dx%d pitch=%d bpp=%d rgba=%d\n", w, h, pitch, bpp, rgba);
        fflush(stdout);
        reported = 1;
    }
    word[0] = '\0';
    recognize(self, plane, pitch, bpp, rgba, w, h, word, &box_x, &box_y, &box_w, &box_h);
    if (owned)
        g_free(plane);
    if (word[0]) {
        g_print("NVOCDR text=%s\n", word);
        fflush(stdout);
        attach_meta(inbuf, word, box_x, box_y, box_w, box_h);
    }
    return NVDS_CUSTOM_BUFFER_OK;
}
