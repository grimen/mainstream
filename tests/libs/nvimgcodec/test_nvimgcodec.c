/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for portable nvImageCodec (#210) from public docs, not the impl:
 *   https://docs.nvidia.com/cuda/nvimagecodec/
 *   Decoder().read(path) / decode(bytes) → Image with width/height
 *   JPEG in/out via turbojpeg and/or VA vajpegdec (not CUDA nvJPEG extras)
 *
 * Fixture rgb_32x24.jpg is a baseline JPEG whose SOF is 32x24 (ITU-T T.81).
 * Live decode/encode SKIP only if no portable JPEG decoder is available.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvimgcodec.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifndef NVIMGCODEC_FIXTURE_JPEG
#define NVIMGCODEC_FIXTURE_JPEG "rgb_32x24.jpg"
#endif

static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *fp;
    unsigned char *buf;
    long sz;

    fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    buf = malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *len = (size_t)sz;
    return buf;
}

static void test_jpeg_sof_info(const unsigned char *jpeg, size_t len)
{
    uint32_t w = 0, h = 0;
    CHECK(nvimgcodec_jpeg_info(NULL, 0, &w, &h) != NVIMGCODEC_STATUS_SUCCESS, "info null");
    CHECK(nvimgcodec_jpeg_info(jpeg, 3, &w, &h) != NVIMGCODEC_STATUS_SUCCESS, "info truncated");
    CHECK(nvimgcodec_jpeg_info(jpeg, len, &w, &h) == NVIMGCODEC_STATUS_SUCCESS, "info sof");
    CHECK(w == 32 && h == 24, "fixture SOF is 32x24");
}

static void test_bad_inputs(void)
{
    NvImgCodecImage img;
    unsigned char *enc = NULL;
    size_t elen = 0;
    unsigned char rgb[8];

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(NULL, 4, &img) == NVIMGCODEC_STATUS_INVALID_PARAMETER, "dec null");
    CHECK(nvimgcodec_decode_file(NULL, &img) == NVIMGCODEC_STATUS_INVALID_PARAMETER, "file null");
    CHECK(nvimgcodec_decode_mem("notjpeg", 7, &img) != NVIMGCODEC_STATUS_SUCCESS, "dec garbage");
    CHECK(nvimgcodec_encode_rgb(NULL, 2, 2, 0, 90, &enc, &elen) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "enc null rgb");
    CHECK(nvimgcodec_encode_rgb(rgb, 0, 2, 0, 90, &enc, &elen) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "enc zero width");
}

static void test_decode_fixture(const unsigned char *jpeg, size_t len)
{
    NvImgCodecImage img;
    NvImgCodecImage from_file;

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(jpeg, len, &img) == NVIMGCODEC_STATUS_SUCCESS, "decode mem");
    CHECK(img.width == 32, "decoded width 32");
    CHECK(img.height == 24, "decoded height 24");
    CHECK(img.channels == 3, "decoded RGB channels");
    CHECK(img.data != NULL, "decoded host pointer");
    CHECK(img.nbytes >= 32u * 24u * 3u, "decoded nbytes");
    CHECK(img.stride >= 32u * 3u, "decoded stride");
    nvimgcodec_image_reset(&img);
    CHECK(img.data == NULL, "reset frees");

    memset(&from_file, 0, sizeof from_file);
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_JPEG, &from_file) == NVIMGCODEC_STATUS_SUCCESS,
          "decode file");
    CHECK(from_file.width == 32 && from_file.height == 24, "file 32x24");
    nvimgcodec_image_reset(&from_file);
}

static void test_encode_roundtrip(void)
{
    const uint32_t w = 16, h = 8;
    unsigned char rgb[16 * 8 * 3];
    unsigned char *jpeg = NULL;
    size_t jlen = 0;
    NvImgCodecImage img;
    uint32_t i;

    for (i = 0; i < w * h; i++) {
        rgb[i * 3 + 0] = (unsigned char)(i & 0xff);
        rgb[i * 3 + 1] = 40;
        rgb[i * 3 + 2] = 200;
    }
    if (nvimgcodec_encode_rgb(rgb, w, h, 0, 85, &jpeg, &jlen) != NVIMGCODEC_STATUS_SUCCESS) {
        printf("note: encode roundtrip unavailable (no turbojpeg/vajpegenc/jpegenc)\n");
        return;
    }
    CHECK(jpeg != NULL && jlen > 4 && jpeg[0] == 0xff && jpeg[1] == 0xd8, "jpeg soi");
    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(jpeg, jlen, &img) == NVIMGCODEC_STATUS_SUCCESS, "roundtrip decode");
    CHECK(img.width == w && img.height == h && img.channels == 3, "roundtrip size");
    nvimgcodec_image_reset(&img);
    nvimgcodec_free(jpeg);
}

static void test_progressive_optimized_jpeg(void)
{
    unsigned char rgb[16 * 8 * 3] = {0};
    unsigned char *jpeg = NULL;
    size_t len = 0;
    int has_progressive_sof = 0;
    NvImgCodecImage image = {0};

    if (!nvimgcodec_has_turbojpeg())
        return;
    CHECK(
        nvimgcodec_encode_rgb_ex(rgb, 16, 8, 0, 75, 2,
                                 NVIMGCODEC_ENCODE_PROGRESSIVE | NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN,
                                 &jpeg, &len) == NVIMGCODEC_STATUS_SUCCESS,
        "progressive optimized JPEG encode");
    if (!jpeg)
        return;
    for (size_t i = 0; i + 1 < len; i++) {
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xda)
            break;
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xc2)
            has_progressive_sof = 1;
    }
    CHECK(has_progressive_sof, "progressive JPEG SOF2 marker");
    CHECK(nvimgcodec_decode_mem(jpeg, len, &image) == NVIMGCODEC_STATUS_SUCCESS,
          "progressive JPEG decodes");
    CHECK(image.width == 16 && image.height == 8, "progressive JPEG dimensions");
    nvimgcodec_image_reset(&image);
    nvimgcodec_free(jpeg);
}

int main(void)
{
    size_t len = 0;
    unsigned char *jpeg;
    const char *backend;

    jpeg = slurp(NVIMGCODEC_FIXTURE_JPEG, &len);
    CHECK(jpeg != NULL && len > 4, "fixture rgb_32x24.jpg");
    if (!jpeg)
        return 1;

    CHECK(jpeg[0] == 0xff && jpeg[1] == 0xd8, "fixture SOI");
    backend = nvimgcodec_backend();
    CHECK(backend != NULL, "backend name");
    CHECK(strstr(backend, "nvjpeg") == NULL, "must not load CUDA nvJPEG extras");
    test_jpeg_sof_info(jpeg, len);
    test_bad_inputs();

    if (!nvimgcodec_available()) {
        printf("SKIP no portable JPEG decoder\n");
        free(jpeg);
        return g_fail ? 1 : 0;
    }

    test_decode_fixture(jpeg, len);
    test_encode_roundtrip();
    test_progressive_optimized_jpeg();
    free(jpeg);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvimgcodec: all checks passed (backend=%s)\n", nvimgcodec_backend());
    return 0;
}
