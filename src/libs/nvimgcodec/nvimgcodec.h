/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable nvImageCodec job API (packet #210).
 *
 * Public Python surface (docs.nvidia.com/cuda/nvimagecodec): Decoder.read /
 * decode and Encoder.write / encode. JPEG via libjpeg-turbo and/or GStreamer
 * vajpegdec/vajpegenc (jpegdec/jpegenc fallback). Does not load CUDA nvJPEG,
 * nvJPEG2k, or nvTIFF extras. Not the frozen includes/ tree.
 */
#ifndef NVIMGCODEC_H
#define NVIMGCODEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Status codes match the public Apache nvImageCodec C API names/values. */
#define NVIMGCODEC_STATUS_SUCCESS 0
#define NVIMGCODEC_STATUS_INVALID_PARAMETER 2
#define NVIMGCODEC_STATUS_BAD_CODESTREAM 3
#define NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED 4
#define NVIMGCODEC_STATUS_EXECUTION_FAILED 6
#define NVIMGCODEC_STATUS_MISSED_DEPENDENCIES 10

typedef struct NvImgCodecImage {
    uint32_t width;
    uint32_t height;
    uint32_t channels; /* interleaved RGB = 3 */
    uint32_t stride;   /* bytes per row */
    unsigned char *data;
    size_t nbytes;
} NvImgCodecImage;

/* 1 if a JPEG decode backend is linked/usable. */
int nvimgcodec_available(void);
int nvimgcodec_has_turbojpeg(void);
int nvimgcodec_has_vajpegdec(void);
/* "turbojpeg", "vajpegdec", "jpegdec", or "none". Never "nvjpeg". */
const char *nvimgcodec_backend(void);

int nvimgcodec_jpeg_info(const void *bytes, size_t len, uint32_t *width, uint32_t *height);
int nvimgcodec_decode_mem(const void *bytes, size_t len, NvImgCodecImage *out);
int nvimgcodec_decode_file(const char *path, NvImgCodecImage *out);

/* quality 1–100; 0 → 90. stride 0 → width*3. Caller nvimgcodec_free(*out_jpeg). */
int nvimgcodec_encode_rgb(const unsigned char *rgb, uint32_t width, uint32_t height,
                          uint32_t stride, int quality, unsigned char **out_jpeg, size_t *out_len);

void nvimgcodec_image_reset(NvImgCodecImage *img);
void nvimgcodec_free(void *p);

#ifdef __cplusplus
}
#endif

#endif
