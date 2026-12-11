/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable nvImageCodec job API.
 *
 * Public Python surface (docs.nvidia.com/cuda/nvimagecodec): Decoder.read /
 * decode and Encoder.write / encode. JPEG via libjpeg-turbo and/or GStreamer
 * vajpegdec/vajpegenc (jpegdec/jpegenc fallback); JPEG2000/PNG via GStreamer
 * and TIFF via libtiff. Does not load CUDA nvJPEG, nvJPEG2k, or nvTIFF extras.
 * Not the frozen includes/ tree.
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
#define NVIMGCODEC_STATUS_INTERNAL_ERROR 8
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
int nvimgcodec_has_vajpegenc(void);
/* Selected JPEG decoder and encoder factories, independently. "none" means
 * the requested direction is unavailable. Set NVIMGCODEC_DECODER_BACKEND and
 * NVIMGCODEC_ENCODER_BACKEND to "va" or "turbojpeg" per direction; unset or
 * "auto" uses the normal preference. NVIMGCODEC_BACKEND is the legacy default
 * for both directions when a direction setting is absent. */
const char *nvimgcodec_backend(void);
const char *nvimgcodec_encoder_backend(void);

int nvimgcodec_jpeg_info(const void *bytes, size_t len, uint32_t *width, uint32_t *height);
int nvimgcodec_decode_mem(const void *bytes, size_t len, NvImgCodecImage *out);
/* Portable JPEG flags; nondefault flags require libjpeg-turbo. */
#define NVIMGCODEC_DECODE_FAST_DCT 1
#define NVIMGCODEC_DECODE_FAST_UPSAMPLE 2
int nvimgcodec_decode_mem_ex(const void *bytes, size_t len, int flags, NvImgCodecImage *out);
/* A file that cannot be opened or read is INTERNAL_ERROR, as in
 * nvImageCodec, whose status list has no file status. A readable file is
 * decoded as nvimgcodec_decode_mem decodes its bytes. A JPEG that a decoder
 * rejects as corrupt is BAD_CODESTREAM, even after a fallback also fails. */
int nvimgcodec_decode_file(const char *path, NvImgCodecImage *out);

#define NVIMGCODEC_FORMAT_JPEG 1
#define NVIMGCODEC_FORMAT_JPEG2K 2
#define NVIMGCODEC_FORMAT_TIFF 3
#define NVIMGCODEC_FORMAT_PNG 4
int nvimgcodec_decode_mem_format(const void *bytes, size_t len, int format, NvImgCodecImage *out);
int nvimgcodec_decode_mem_format_ex(const void *bytes, size_t len, int format, uint32_t image_idx,
                                    NvImgCodecImage *out);

/* quality 1–100; 0 → 90. stride 0 → width*3. Caller nvimgcodec_free(*out_jpeg). */
int nvimgcodec_encode_rgb(const unsigned char *rgb, uint32_t width, uint32_t height,
                          uint32_t stride, int quality, unsigned char **out_jpeg, size_t *out_len);
#define NVIMGCODEC_ENCODE_PROGRESSIVE 1
#define NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN 2
/* chroma: 0=4:2:0, 1=4:2:2, 2=4:4:4. */
int nvimgcodec_encode_rgb_ex(const unsigned char *rgb, uint32_t width, uint32_t height,
                             uint32_t stride, int quality, int chroma, int flags,
                             unsigned char **out_jpeg, size_t *out_len);
int nvimgcodec_encode_rgb_format(const unsigned char *rgb, uint32_t width, uint32_t height,
                                 uint32_t stride, int format, unsigned char **out_bytes,
                                 size_t *out_len);

void nvimgcodec_image_reset(NvImgCodecImage *img);
void nvimgcodec_free(void *p);

#ifdef __cplusplus
}
#endif

#endif
