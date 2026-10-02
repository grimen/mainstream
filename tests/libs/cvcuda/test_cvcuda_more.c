/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Packet #388 — flip, rotate90, threshold, erode, dilate, pad.
 *
 * Oracle pixels are the cvcuda.h formulas (not a second call into the op).
 * Hand literals below are counted from a 3×4 ramp, so a constant image or a
 * swapped corner cannot pass. CPU backend always. --amd forces HIP and
 * compares host-tensor and device-tensor results to that CPU output
 * (integer ops, tolerance 0).
 *
 *   cvcuda_more       CPU
 *   cvcuda_more_amd   HIP_VISIBLE_DEVICES=0, prints CVCUDA_AMD_OK
 */
#include <stdio.h>
#include <string.h>

#include "cvcuda.h"

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int ok_call(int st, const char *msg)
{
    CHECK(st == CVCUDA_OK, msg);
    return st == CVCUDA_OK;
}

static uint8_t *px(const CvcudaTensor *t, int y, int x)
{
    return (uint8_t *)t->data + (size_t)y * (size_t)t->row_stride + (size_t)x * (size_t)t->channels;
}

static void expect_u8(const CvcudaTensor *t, int y, int x, int c, int v, const char *msg)
{
    if (!t || !t->data || y < 0 || x < 0 || c < 0 || y >= t->height || x >= t->width ||
        c >= t->channels) {
        CHECK(0, msg);
        return;
    }
    if (px(t, y, x)[c] != (uint8_t)v)
        fprintf(stderr, "  %s (%d,%d,%d) got %u exp %d\n", msg, y, x, c, px(t, y, x)[c], v);
    CHECK(px(t, y, x)[c] == (uint8_t)v, msg);
}

static void same(const CvcudaTensor *got, const CvcudaTensor *exp, const char *msg)
{
    int y, x, c, diff = 0;
    if (!got || !exp || !got->data || !exp->data || got->height != exp->height ||
        got->width != exp->width || got->channels != exp->channels) {
        CHECK(0, msg);
        return;
    }
    for (y = 0; y < exp->height; y++) {
        for (x = 0; x < exp->width; x++) {
            for (c = 0; c < exp->channels; c++) {
                if (px(got, y, x)[c] != px(exp, y, x)[c]) {
                    if (diff < 3) {
                        fprintf(stderr, "  %s (%d,%d,%d) got %u exp %u\n", msg, y, x, c,
                                px(got, y, x)[c], px(exp, y, x)[c]);
                    }
                    diff++;
                }
            }
        }
    }
    CHECK(diff == 0, msg);
}

static unsigned checksum(const CvcudaTensor *t)
{
    unsigned s = 0;
    int y, x, c;
    if (!t || !t->data)
        return 0;
    for (y = 0; y < t->height; y++)
        for (x = 0; x < t->width; x++)
            for (c = 0; c < t->channels; c++)
                s += px(t, y, x)[c];
    return s;
}

/* 3×4×3 ramp. Corner (0,0) ch0 is 1 and is unique in that channel. */
static void fill_ramp(CvcudaTensor *t)
{
    int y, x, c, v;
    for (y = 0; y < t->height; y++) {
        for (x = 0; x < t->width; x++) {
            for (c = 0; c < t->channels; c++) {
                if (c == 0)
                    v = y * 10 + x + 1;
                else if (c == 1)
                    v = 100 + y * 3 + x;
                else
                    v = 200 + y + x * 5;
                px(t, y, x)[c] = (uint8_t)v;
            }
        }
    }
}

static const uint8_t GRAY[9] = {1, 50, 3, 4, 9, 8, 7, 2, 6};
/* Replicate 3×3 min / max, counted by hand from GRAY. */
static const uint8_t GRAY_ERODE[9] = {1, 1, 3, 1, 1, 2, 2, 2, 2};
static const uint8_t GRAY_DILATE[9] = {50, 50, 50, 50, 50, 50, 9, 9, 9};

static void fill_gray(CvcudaTensor *t)
{
    int i;
    for (i = 0; i < 9; i++)
        px(t, i / 3, i % 3)[0] = GRAY[i];
}

static int alloc_u8(CvcudaTensor *t, int h, int w, int c, int device)
{
    memset(t, 0, sizeof *t);
    return cvcuda_tensor_alloc(t, h, w, c, CVCUDA_DTYPE_U8, device);
}

static void map_flip(int code, int y, int x, int h, int w, int *sy, int *sx)
{
    if (code == 0) {
        *sx = x;
        *sy = h - 1 - y;
    }
    else if (code > 0) {
        *sx = w - 1 - x;
        *sy = y;
    }
    else {
        *sx = w - 1 - x;
        *sy = h - 1 - y;
    }
}

static void map_rot(int k, int y, int x, int h, int w, int *sy, int *sx)
{
    if (k == 1) {
        *sy = x;
        *sx = w - 1 - y;
    }
    else if (k == 2) {
        *sy = h - 1 - y;
        *sx = w - 1 - x;
    }
    else {
        *sy = h - 1 - x;
        *sx = y;
    }
}

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static void paint_copy(const CvcudaTensor *src, CvcudaTensor *dst, int sy, int sx, int y, int x)
{
    int c;
    for (c = 0; c < src->channels; c++)
        px(dst, y, x)[c] = px(src, sy, sx)[c];
}

static void ref_flip(const CvcudaTensor *src, CvcudaTensor *dst, int code)
{
    int y, x, sy, sx;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            map_flip(code, y, x, src->height, src->width, &sy, &sx);
            paint_copy(src, dst, sy, sx, y, x);
        }
    }
}

static void ref_rot(const CvcudaTensor *src, CvcudaTensor *dst, int k)
{
    int y, x, sy, sx;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            map_rot(k, y, x, src->height, src->width, &sy, &sx);
            paint_copy(src, dst, sy, sx, y, x);
        }
    }
}

static void ref_thresh(const CvcudaTensor *src, CvcudaTensor *dst, int thresh, int maxval)
{
    int y, x, c, v;
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                v = px(src, y, x)[c];
                px(dst, y, x)[c] = (uint8_t)(v > thresh ? maxval : 0);
            }
        }
    }
}

static void ref_morph(const CvcudaTensor *src, CvcudaTensor *dst, int dilate)
{
    int y, x, c, dy, dx, acc, v;
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                acc = dilate ? 0 : 255;
                for (dy = -1; dy <= 1; dy++) {
                    int sy = clamp_i(y + dy, 0, src->height - 1);
                    for (dx = -1; dx <= 1; dx++) {
                        int sx = clamp_i(x + dx, 0, src->width - 1);
                        v = px(src, sy, sx)[c];
                        if (dilate) {
                            if (v > acc)
                                acc = v;
                        }
                        else if (v < acc) {
                            acc = v;
                        }
                    }
                }
                px(dst, y, x)[c] = (uint8_t)acc;
            }
        }
    }
}

static void ref_pad(const CvcudaTensor *src, CvcudaTensor *dst, int top, int left, int value)
{
    int y, x, c, sy, sx;
    for (y = 0; y < dst->height; y++) {
        sy = y - top;
        for (x = 0; x < dst->width; x++) {
            sx = x - left;
            if (sy < 0 || sx < 0 || sy >= src->height || sx >= src->width) {
                for (c = 0; c < dst->channels; c++)
                    px(dst, y, x)[c] = (uint8_t)value;
            }
            else {
                paint_copy(src, dst, sy, sx, y, x);
            }
        }
    }
}

static void expect_gray(const CvcudaTensor *t, const uint8_t *lit, const char *msg)
{
    int i, diff = 0;
    CHECK(t && t->data && t->height == 3 && t->width == 3 && t->channels == 1, msg);
    if (!t || !t->data)
        return;
    for (i = 0; i < 9; i++) {
        if (px(t, i / 3, i % 3)[0] != lit[i]) {
            fprintf(stderr, "  %s [%d] got %u exp %u\n", msg, i, px(t, i / 3, i % 3)[0], lit[i]);
            diff++;
        }
    }
    CHECK(diff == 0, msg);
}

typedef struct {
    CvcudaTensor flip_h, flip_v, flip_b;
    CvcudaTensor rot1, rot2, rot3;
    CvcudaTensor thr, erode, dilate, pad;
    CvcudaTensor gerode, gdilate;
} Suite;

static void free_suite(Suite *o)
{
    cvcuda_tensor_free(&o->flip_h);
    cvcuda_tensor_free(&o->flip_v);
    cvcuda_tensor_free(&o->flip_b);
    cvcuda_tensor_free(&o->rot1);
    cvcuda_tensor_free(&o->rot2);
    cvcuda_tensor_free(&o->rot3);
    cvcuda_tensor_free(&o->thr);
    cvcuda_tensor_free(&o->erode);
    cvcuda_tensor_free(&o->dilate);
    cvcuda_tensor_free(&o->pad);
    cvcuda_tensor_free(&o->gerode);
    cvcuda_tensor_free(&o->gdilate);
}

static void run_suite(const CvcudaTensor *rgb, const CvcudaTensor *gray, Suite *o)
{
    free_suite(o);
    ok_call(cvcuda_flip(rgb, &o->flip_h, 1), "flip horizontal");
    ok_call(cvcuda_flip(rgb, &o->flip_v, 0), "flip vertical");
    ok_call(cvcuda_flip(rgb, &o->flip_b, -1), "flip both");
    ok_call(cvcuda_rotate90(rgb, &o->rot1, 1), "rotate90 k=1");
    ok_call(cvcuda_rotate90(rgb, &o->rot2, 2), "rotate90 k=2");
    ok_call(cvcuda_rotate90(rgb, &o->rot3, 3), "rotate90 k=3");
    ok_call(cvcuda_threshold(rgb, &o->thr, 12, 200), "threshold");
    ok_call(cvcuda_erode(rgb, &o->erode), "erode");
    ok_call(cvcuda_dilate(rgb, &o->dilate), "dilate");
    ok_call(cvcuda_pad(rgb, &o->pad, 1, 2, 1, 0, 7), "pad");
    ok_call(cvcuda_erode(gray, &o->gerode), "erode gray");
    ok_call(cvcuda_dilate(gray, &o->gdilate), "dilate gray");
}

static void cmp_suite(const Suite *got, const Suite *exp, const char *tag)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%s flip-h", tag);
    same(&got->flip_h, &exp->flip_h, buf);
    snprintf(buf, sizeof buf, "%s flip-v", tag);
    same(&got->flip_v, &exp->flip_v, buf);
    snprintf(buf, sizeof buf, "%s flip-b", tag);
    same(&got->flip_b, &exp->flip_b, buf);
    snprintf(buf, sizeof buf, "%s rot1", tag);
    same(&got->rot1, &exp->rot1, buf);
    snprintf(buf, sizeof buf, "%s rot2", tag);
    same(&got->rot2, &exp->rot2, buf);
    snprintf(buf, sizeof buf, "%s rot3", tag);
    same(&got->rot3, &exp->rot3, buf);
    snprintf(buf, sizeof buf, "%s thr", tag);
    same(&got->thr, &exp->thr, buf);
    snprintf(buf, sizeof buf, "%s erode", tag);
    same(&got->erode, &exp->erode, buf);
    snprintf(buf, sizeof buf, "%s dilate", tag);
    same(&got->dilate, &exp->dilate, buf);
    snprintf(buf, sizeof buf, "%s pad", tag);
    same(&got->pad, &exp->pad, buf);
    snprintf(buf, sizeof buf, "%s gerode", tag);
    same(&got->gerode, &exp->gerode, buf);
    snprintf(buf, sizeof buf, "%s gdilate", tag);
    same(&got->gdilate, &exp->gdilate, buf);
}

static unsigned take_sum(const CvcudaTensor *dev, const CvcudaTensor *cpu, const char *msg)
{
    CvcudaTensor host;
    unsigned s = 0;
    memset(&host, 0, sizeof host);
    if (ok_call(cvcuda_tensor_to_host(dev, &host), msg)) {
        same(&host, cpu, msg);
        s = checksum(&host);
    }
    cvcuda_tensor_free(&host);
    return s;
}

static void check_against_formula(const Suite *o, const CvcudaTensor *rgb, const CvcudaTensor *gray)
{
    CvcudaTensor ref;
    CHECK(o->rot1.height == rgb->width && o->rot1.width == rgb->height, "rot1 shape");
    CHECK(o->rot2.height == rgb->height && o->rot2.width == rgb->width, "rot2 shape");
    CHECK(o->rot3.height == rgb->width && o->rot3.width == rgb->height, "rot3 shape");
    CHECK(o->pad.height == rgb->height + 3 && o->pad.width == rgb->width + 1, "pad shape");

    /* Hand-counted from the ramp. Top-left ch0 == 1 moves under flip/rotate. */
    expect_u8(&o->flip_h, 0, 0, 0, 4, "flip-h corner");
    expect_u8(&o->flip_h, 0, 0, 1, 103, "flip-h ch1");
    expect_u8(&o->flip_h, 0, 0, 2, 215, "flip-h ch2");
    expect_u8(&o->flip_h, 0, 3, 0, 1, "flip-h moved unique");
    expect_u8(&o->flip_v, 0, 0, 0, 21, "flip-v corner");
    expect_u8(&o->flip_v, 2, 0, 0, 1, "flip-v moved unique");
    expect_u8(&o->flip_b, 0, 0, 0, 24, "flip-both corner");
    expect_u8(&o->rot1, 0, 0, 0, 4, "rot1 (0,0)");
    expect_u8(&o->rot1, 3, 0, 0, 1, "rot1 unique");
    expect_u8(&o->rot1, 0, 2, 0, 24, "rot1 (0,2)");
    expect_u8(&o->rot2, 0, 0, 0, 24, "rot2 (0,0)");
    expect_u8(&o->rot2, 2, 3, 0, 1, "rot2 unique");
    expect_u8(&o->rot3, 0, 0, 0, 21, "rot3 (0,0)");
    expect_u8(&o->rot3, 0, 2, 0, 1, "rot3 unique");
    expect_u8(&o->thr, 1, 1, 0, 0, "thresh equal stays 0");
    expect_u8(&o->thr, 1, 2, 0, 200, "thresh greater");
    expect_u8(&o->thr, 0, 0, 1, 200, "thresh ch1");
    expect_u8(&o->erode, 1, 1, 0, 1, "erode interior ch0");
    expect_u8(&o->erode, 1, 1, 1, 100, "erode interior ch1");
    expect_u8(&o->erode, 1, 1, 2, 200, "erode interior ch2");
    expect_u8(&o->dilate, 1, 1, 0, 23, "dilate interior ch0");
    expect_u8(&o->dilate, 1, 1, 1, 108, "dilate interior ch1");
    expect_u8(&o->dilate, 1, 1, 2, 212, "dilate interior ch2");
    expect_u8(&o->pad, 0, 0, 0, 7, "pad border");
    expect_u8(&o->pad, 0, 0, 2, 7, "pad border ch2");
    expect_u8(&o->pad, 1, 1, 0, 1, "pad interior unique");
    expect_u8(&o->pad, 1, 0, 0, 7, "pad left");
    expect_u8(&o->pad, 3, 4, 0, 24, "pad bottom-right src");
    expect_u8(&o->pad, 4, 1, 0, 7, "pad bottom");
    expect_gray(&o->gerode, GRAY_ERODE, "gray erode");
    expect_gray(&o->gdilate, GRAY_DILATE, "gray dilate");

    memset(&ref, 0, sizeof ref);
    CHECK(alloc_u8(&ref, rgb->height, rgb->width, rgb->channels, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "ref flip");
    ref_flip(rgb, &ref, 1);
    same(&o->flip_h, &ref, "formula flip-h");
    ref_flip(rgb, &ref, 0);
    same(&o->flip_v, &ref, "formula flip-v");
    ref_flip(rgb, &ref, -1);
    same(&o->flip_b, &ref, "formula flip-b");
    cvcuda_tensor_free(&ref);

    CHECK(alloc_u8(&ref, rgb->width, rgb->height, rgb->channels, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "ref rot1");
    ref_rot(rgb, &ref, 1);
    same(&o->rot1, &ref, "formula rot1");
    cvcuda_tensor_free(&ref);
    CHECK(alloc_u8(&ref, rgb->height, rgb->width, rgb->channels, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "ref rot2");
    ref_rot(rgb, &ref, 2);
    same(&o->rot2, &ref, "formula rot2");
    cvcuda_tensor_free(&ref);
    CHECK(alloc_u8(&ref, rgb->width, rgb->height, rgb->channels, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "ref rot3");
    ref_rot(rgb, &ref, 3);
    same(&o->rot3, &ref, "formula rot3");
    cvcuda_tensor_free(&ref);

    CHECK(alloc_u8(&ref, rgb->height, rgb->width, rgb->channels, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "ref thr");
    ref_thresh(rgb, &ref, 12, 200);
    same(&o->thr, &ref, "formula threshold");
    ref_morph(rgb, &ref, 0);
    same(&o->erode, &ref, "formula erode");
    ref_morph(rgb, &ref, 1);
    same(&o->dilate, &ref, "formula dilate");
    cvcuda_tensor_free(&ref);

    CHECK(alloc_u8(&ref, rgb->height + 3, rgb->width + 1, rgb->channels, CVCUDA_DEVICE_HOST) ==
              CVCUDA_OK,
          "ref pad");
    ref_pad(rgb, &ref, 1, 1, 7);
    same(&o->pad, &ref, "formula pad");
    cvcuda_tensor_free(&ref);

    CHECK(alloc_u8(&ref, 3, 3, 1, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "ref gray");
    ref_morph(gray, &ref, 0);
    same(&o->gerode, &ref, "formula gray erode");
    ref_morph(gray, &ref, 1);
    same(&o->gdilate, &ref, "formula gray dilate");
    cvcuda_tensor_free(&ref);
}

static void test_invalid(void)
{
    CvcudaTensor src, dst, bad, tmp;
    uint8_t tiny[16];
    uint8_t keep;
    memset(&src, 0, sizeof src);
    memset(&dst, 0, sizeof dst);
    memset(&bad, 0, sizeof bad);
    memset(&tmp, 0, sizeof tmp);
    memset(tiny, 0, sizeof tiny);

    CHECK(cvcuda_flip(NULL, &dst, 1) == CVCUDA_ERR_INVALID, "flip null src");
    CHECK(cvcuda_flip(&src, NULL, 0) == CVCUDA_ERR_INVALID, "flip null dst");
    CHECK(cvcuda_rotate90(NULL, &dst, 1) == CVCUDA_ERR_INVALID, "rot null");
    CHECK(cvcuda_erode(NULL, &dst) == CVCUDA_ERR_INVALID, "erode null");
    CHECK(cvcuda_dilate(&src, NULL) == CVCUDA_ERR_INVALID, "dilate null dst");
    CHECK(cvcuda_pad(NULL, &dst, 0, 0, 0, 0, 0) == CVCUDA_ERR_INVALID, "pad null");
    CHECK(cvcuda_threshold(NULL, &dst, 1, 1) == CVCUDA_ERR_INVALID, "thr null");

    bad.data = tiny;
    bad.height = 0;
    bad.width = 4;
    bad.channels = 1;
    bad.dtype = CVCUDA_DTYPE_U8;
    bad.row_stride = 4;
    bad.nbytes = 4;
    CHECK(cvcuda_flip(&bad, &dst, 1) == CVCUDA_ERR_INVALID, "empty height");
    bad.height = 4;
    bad.width = 0;
    CHECK(cvcuda_rotate90(&bad, &dst, 1) == CVCUDA_ERR_INVALID, "empty width");
    bad.width = 4;
    bad.channels = 0;
    CHECK(cvcuda_threshold(&bad, &dst, 1, 1) == CVCUDA_ERR_INVALID, "empty channels");

    bad.channels = 3;
    bad.height = 100;
    bad.width = 100;
    bad.row_stride = 300;
    bad.nbytes = 1;
    bad.data = tiny;
    CHECK(cvcuda_flip(&bad, &dst, 1) == CVCUDA_ERR_INVALID, "short nbytes");
    CHECK(dst.data == NULL, "short nbytes does not alloc");
    bad.row_stride = 1;
    bad.nbytes = 1000;
    bad.height = 4;
    bad.width = 4;
    CHECK(cvcuda_pad(&bad, &dst, 1, 1, 1, 1, 0) == CVCUDA_ERR_INVALID, "short stride");

    CHECK(alloc_u8(&src, 3, 4, 3, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "inv src");
    fill_ramp(&src);
    keep = px(&src, 0, 0)[0];
    CHECK(cvcuda_rotate90(&src, &dst, 0) == CVCUDA_ERR_INVALID, "k=0");
    CHECK(cvcuda_rotate90(&src, &dst, 4) == CVCUDA_ERR_INVALID, "k=4");
    CHECK(cvcuda_rotate90(&src, &dst, -1) == CVCUDA_ERR_INVALID, "k=-1");
    CHECK(cvcuda_threshold(&src, &dst, 10, 256) == CVCUDA_ERR_INVALID, "maxval 256");
    CHECK(cvcuda_threshold(&src, &dst, 10, -1) == CVCUDA_ERR_INVALID, "maxval -1");
    CHECK(cvcuda_pad(&src, &dst, -1, 0, 0, 0, 0) == CVCUDA_ERR_INVALID, "pad top < 0");
    CHECK(cvcuda_pad(&src, &dst, 0, 0, 0, 0, 256) == CVCUDA_ERR_INVALID, "pad value 256");
    CHECK(cvcuda_flip(&src, &src, 1) == CVCUDA_ERR_INVALID, "inplace flip");
    CHECK(px(&src, 0, 0)[0] == keep, "inplace did not write");

    CHECK(alloc_u8(&tmp, 2, 2, 2, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "c2");
    CHECK(cvcuda_erode(&tmp, &dst) == CVCUDA_ERR_UNSUPPORTED, "erode c2");
    CHECK(cvcuda_dilate(&tmp, &dst) == CVCUDA_ERR_UNSUPPORTED, "dilate c2");
    cvcuda_tensor_free(&tmp);
    CHECK(alloc_u8(&tmp, 2, 2, 5, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "c5");
    CHECK(cvcuda_flip(&tmp, &dst, 1) == CVCUDA_ERR_UNSUPPORTED, "flip c5");
    cvcuda_tensor_free(&tmp);
    CHECK(cvcuda_tensor_alloc(&tmp, 2, 2, 1, CVCUDA_DTYPE_F32, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "f32");
    CHECK(cvcuda_threshold(&tmp, &dst, 1, 1) == CVCUDA_ERR_UNSUPPORTED, "thr f32");
    CHECK(cvcuda_rotate90(&tmp, &dst, 1) == CVCUDA_ERR_UNSUPPORTED, "rot f32");
    cvcuda_tensor_free(&tmp);

    /* Strict '>' : 10 > 10 is false, 10 > 9 is true. */
    CHECK(alloc_u8(&tmp, 1, 1, 1, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "1x1");
    px(&tmp, 0, 0)[0] = 10;
    CHECK(ok_call(cvcuda_threshold(&tmp, &dst, 10, 255), "thr eq"), "thr eq call");
    if (dst.data)
        expect_u8(&dst, 0, 0, 0, 0, "10 > 10");
    cvcuda_tensor_free(&dst);
    CHECK(ok_call(cvcuda_threshold(&tmp, &dst, 9, 7), "thr gt"), "thr gt call");
    if (dst.data)
        expect_u8(&dst, 0, 0, 0, 7, "10 > 9");
    cvcuda_tensor_free(&dst);

    /* Any positive flipCode is horizontal; code 2 matches code 1. */
    {
        CvcudaTensor a, b;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        CHECK(ok_call(cvcuda_flip(&src, &a, 1), "flip 1"), "flip 1 call");
        CHECK(ok_call(cvcuda_flip(&src, &b, 2), "flip 2"), "flip 2 call");
        if (a.data && b.data)
            same(&b, &a, "flip code 2 == 1");
        cvcuda_tensor_free(&a);
        cvcuda_tensor_free(&b);
    }

    /* 4-channel horizontal flip moves the first pixel to the far column. */
    CHECK(alloc_u8(&tmp, 2, 2, 4, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "c4");
    px(&tmp, 0, 0)[0] = 1;
    px(&tmp, 0, 0)[1] = 2;
    px(&tmp, 0, 0)[2] = 3;
    px(&tmp, 0, 0)[3] = 4;
    px(&tmp, 0, 1)[0] = 5;
    px(&tmp, 0, 1)[1] = 6;
    px(&tmp, 0, 1)[2] = 7;
    px(&tmp, 0, 1)[3] = 8;
    CHECK(ok_call(cvcuda_flip(&tmp, &dst, 1), "flip c4"), "flip c4 call");
    if (dst.data) {
        expect_u8(&dst, 0, 0, 0, 5, "c4 moved");
        expect_u8(&dst, 0, 0, 3, 8, "c4 last ch");
        expect_u8(&dst, 0, 1, 0, 1, "c4 unique back");
    }
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&tmp);
    cvcuda_tensor_free(&src);
}

int main(int argc, char **argv)
{
    int amd = argc > 1 && strcmp(argv[1], "--amd") == 0;
    CvcudaTensor rgb, gray, rgb_d, gray_d;
    Suite cpu, hip_host, dev;
    unsigned sum_flip = 0, sum_rot = 0, sum_thr = 0, sum_erode = 0, sum_dilate = 0, sum_pad = 0;

    memset(&rgb, 0, sizeof rgb);
    memset(&gray, 0, sizeof gray);
    memset(&rgb_d, 0, sizeof rgb_d);
    memset(&gray_d, 0, sizeof gray_d);
    memset(&cpu, 0, sizeof cpu);
    memset(&hip_host, 0, sizeof hip_host);
    memset(&dev, 0, sizeof dev);

    if (amd && !cvcuda_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_CPU) == CVCUDA_OK, "set cpu");
    test_invalid();

    CHECK(alloc_u8(&rgb, 3, 4, 3, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "ramp");
    CHECK(alloc_u8(&gray, 3, 3, 1, CVCUDA_DEVICE_HOST) == CVCUDA_OK, "gray");
    fill_ramp(&rgb);
    fill_gray(&gray);
    run_suite(&rgb, &gray, &cpu);
    check_against_formula(&cpu, &rgb, &gray);

    if (amd) {
        CHECK(cvcuda_set_backend(CVCUDA_BACKEND_HIP) == CVCUDA_OK, "set hip");
        CHECK(strcmp(cvcuda_backend(), "hip") == 0, "backend name");
        test_invalid();
        run_suite(&rgb, &gray, &hip_host);
        cmp_suite(&hip_host, &cpu, "hip-host");

        CHECK(cvcuda_tensor_to_device(&rgb, &rgb_d) == CVCUDA_OK, "rgb H2D");
        CHECK(cvcuda_tensor_to_device(&gray, &gray_d) == CVCUDA_OK, "gray H2D");
        run_suite(&rgb_d, &gray_d, &dev);
        CHECK(dev.flip_h.device == CVCUDA_DEVICE_HIP, "flip result is device");
        CHECK(dev.pad.device == CVCUDA_DEVICE_HIP, "pad result is device");
        sum_flip = take_sum(&dev.flip_h, &cpu.flip_h, "hip-dev flip");
        sum_rot = take_sum(&dev.rot1, &cpu.rot1, "hip-dev rot1");
        sum_thr = take_sum(&dev.thr, &cpu.thr, "hip-dev thr");
        sum_erode = take_sum(&dev.erode, &cpu.erode, "hip-dev erode");
        sum_dilate = take_sum(&dev.dilate, &cpu.dilate, "hip-dev dilate");
        sum_pad = take_sum(&dev.pad, &cpu.pad, "hip-dev pad");
        take_sum(&dev.flip_v, &cpu.flip_v, "hip-dev flip-v");
        take_sum(&dev.flip_b, &cpu.flip_b, "hip-dev flip-b");
        take_sum(&dev.rot2, &cpu.rot2, "hip-dev rot2");
        take_sum(&dev.rot3, &cpu.rot3, "hip-dev rot3");
        take_sum(&dev.gerode, &cpu.gerode, "hip-dev gerode");
        take_sum(&dev.gdilate, &cpu.gdilate, "hip-dev gdilate");
        if (!g_fail) {
            printf("checksum flip=%u rotate90=%u threshold=%u erode=%u dilate=%u pad=%u\n",
                   sum_flip, sum_rot, sum_thr, sum_erode, sum_dilate, sum_pad);
            printf("CVCUDA_AMD_OK ops=flip,rotate90,threshold,erode,dilate,pad\n");
        }
    }

    free_suite(&cpu);
    free_suite(&hip_host);
    free_suite(&dev);
    cvcuda_tensor_free(&rgb);
    cvcuda_tensor_free(&gray);
    cvcuda_tensor_free(&rgb_d);
    cvcuda_tensor_free(&gray_d);
    if (g_fail) {
        fprintf(stderr, "%d FAILURES\n", g_fail);
        return 1;
    }
    if (!amd)
        printf("cvcuda_more cpu ok\n");
    return 0;
}
