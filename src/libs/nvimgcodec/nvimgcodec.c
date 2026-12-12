/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable image jobs for nvImageCodec on AMD: JPEG via libjpeg-turbo/VA,
 * JPEG2000 and PNG via GStreamer, TIFF via libtiff. No CUDA codec extras.
 */
#include "nvimgcodec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>

#ifdef MAINSTREAM_HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

#ifdef MAINSTREAM_HAVE_TIFF
#include <tiffio.h>
#endif

#ifdef MAINSTREAM_HAVE_GST_JPEG
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <pthread.h>
#endif

static const char *backend_request(const char *direction)
{
    const char *backend = getenv(direction);
    if (backend && *backend)
        return backend;
    return getenv("NVIMGCODEC_BACKEND");
}

static int decoder_is_va(void)
{
    const char *backend = backend_request("NVIMGCODEC_DECODER_BACKEND");
    return backend && strcmp(backend, "va") == 0;
}

static int decoder_is_turbojpeg(void)
{
    const char *backend = backend_request("NVIMGCODEC_DECODER_BACKEND");
    return backend && strcmp(backend, "turbojpeg") == 0;
}

static int encoder_is_va(void)
{
    const char *backend = backend_request("NVIMGCODEC_ENCODER_BACKEND");
    return backend && strcmp(backend, "va") == 0;
}

static int encoder_is_turbojpeg(void)
{
    const char *backend = backend_request("NVIMGCODEC_ENCODER_BACKEND");
    return backend && strcmp(backend, "turbojpeg") == 0;
}

void nvimgcodec_free(void *p)
{
    free(p);
}

void nvimgcodec_image_reset(NvImgCodecImage *img)
{
    if (!img)
        return;
    free(img->data);
    memset(img, 0, sizeof *img);
}

int nvimgcodec_jpeg_info(const void *bytes, size_t len, uint32_t *width, uint32_t *height)
{
    const unsigned char *p = bytes;
    size_t i;

    if (!bytes || !width || !height)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    if (len < 4)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    if (p[0] != 0xff || p[1] != 0xd8)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;

    i = 2;
    while (i + 1 < len) {
        unsigned char m;
        unsigned seglen;

        if (p[i] != 0xff) {
            i++;
            continue;
        }
        while (i < len && p[i] == 0xff)
            i++;
        if (i >= len)
            break;
        m = p[i++];
        if (m == 0x00 || m == 0xd8 || m == 0xd9 || m == 0x01 || (m >= 0xd0 && m <= 0xd7))
            continue;
        if (i + 2 > len)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
        seglen = ((unsigned)p[i] << 8) | p[i + 1];
        if (seglen < 2 || i + seglen > len)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
        /* T.81 table B.1: SOF0-3, 5-7, 9-11 and 13-15. C4 (DHT), C8 (JPG)
         * and CC (DAC) share the range but are not frame headers. */
        if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
            if (seglen < 7)
                return NVIMGCODEC_STATUS_BAD_CODESTREAM;
            *height = ((uint32_t)p[i + 3] << 8) | p[i + 4];
            *width = ((uint32_t)p[i + 5] << 8) | p[i + 6];
            if (*width == 0 || *height == 0)
                return NVIMGCODEC_STATUS_BAD_CODESTREAM;
            return NVIMGCODEC_STATUS_SUCCESS;
        }
        if (m == 0xda)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
        i += seglen;
    }
    return NVIMGCODEC_STATUS_BAD_CODESTREAM;
}

static int clamp_quality(int quality)
{
    if (quality <= 0)
        return 90;
    if (quality > 100)
        return 100;
    return quality;
}

/* nvImageCodec's status list has no file status. Its file stream throws a
 * std::runtime_error when the file cannot be opened, and the C API reports
 * any std::exception as INTERNAL_ERROR, so every read failure here is
 * INTERNAL_ERROR. An empty file is read successfully: *buf stays NULL. */
static int slurp_file(const char *path, unsigned char **buf, size_t *len)
{
    struct stat sb;
    FILE *fp;
    long sz;

    *buf = NULL;
    *len = 0;
    fp = fopen(path, "rb");
    if (!fp)
        return NVIMGCODEC_STATUS_INTERNAL_ERROR;
    /* fopen accepts a directory on Linux; only a regular file holds bytes. */
    if (fstat(fileno(fp), &sb) != 0 || !S_ISREG(sb.st_mode) || fseek(fp, 0, SEEK_END) != 0 ||
        (sz = ftell(fp)) < 0) {
        fclose(fp);
        return NVIMGCODEC_STATUS_INTERNAL_ERROR;
    }
    if (sz == 0) {
        fclose(fp);
        return NVIMGCODEC_STATUS_SUCCESS;
    }
    rewind(fp);
    *buf = malloc((size_t)sz);
    if (!*buf || fread(*buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(*buf);
        *buf = NULL;
        fclose(fp);
        return NVIMGCODEC_STATUS_INTERNAL_ERROR;
    }
    fclose(fp);
    *len = (size_t)sz;
    return NVIMGCODEC_STATUS_SUCCESS;
}

#ifdef MAINSTREAM_HAVE_TIFF
typedef struct TiffMemory {
    unsigned char *data;
    size_t size;
    size_t capacity;
    size_t pos;
    int writable;
} TiffMemory;

static tmsize_t tiff_read(thandle_t handle, void *buf, tmsize_t count)
{
    TiffMemory *mem = handle;
    size_t n;
    if (count < 0)
        return 0;
    n = (size_t)count;
    if (mem->pos > mem->size)
        return 0;
    if (n > mem->size - mem->pos)
        n = mem->size - mem->pos;
    memcpy(buf, mem->data + mem->pos, n);
    mem->pos += n;
    return (tmsize_t)n;
}

static tmsize_t tiff_write(thandle_t handle, void *buf, tmsize_t count)
{
    TiffMemory *mem = handle;
    size_t needed, capacity;
    unsigned char *grown;
    if (!mem->writable || count < 0 || (size_t)count > SIZE_MAX - mem->pos)
        return 0;
    needed = mem->pos + (size_t)count;
    if (needed > mem->capacity) {
        capacity = mem->capacity ? mem->capacity : 4096;
        while (capacity < needed) {
            if (capacity > SIZE_MAX / 2)
                return 0;
            capacity *= 2;
        }
        grown = realloc(mem->data, capacity);
        if (!grown)
            return 0;
        mem->data = grown;
        mem->capacity = capacity;
    }
    if (mem->pos > mem->size)
        memset(mem->data + mem->size, 0, mem->pos - mem->size);
    memcpy(mem->data + mem->pos, buf, (size_t)count);
    mem->pos = needed;
    if (mem->size < needed)
        mem->size = needed;
    return count;
}

static toff_t tiff_seek(thandle_t handle, toff_t offset, int whence)
{
    TiffMemory *mem = handle;
    uint64_t base = whence == SEEK_CUR ? mem->pos : (whence == SEEK_END ? mem->size : 0);
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)
        return (toff_t)-1;
    if (offset > SIZE_MAX - base)
        return (toff_t)-1;
    mem->pos = (size_t)(base + offset);
    return (toff_t)mem->pos;
}

static int tiff_close(thandle_t handle)
{
    (void)handle;
    return 0;
}

static toff_t tiff_size(thandle_t handle)
{
    return ((TiffMemory *)handle)->size;
}

static TIFF *tiff_open_memory(TiffMemory *mem, const char *mode)
{
    /* NULL map/unmap procs make libtiff use its own no-mapping stubs. */
    return TIFFClientOpen("nvimgcodec-memory", mode, (thandle_t)mem, tiff_read, tiff_write,
                          tiff_seek, tiff_close, tiff_size, NULL, NULL);
}

static int tiff_decode(const unsigned char *bytes, size_t len, uint32_t image_idx,
                       NvImgCodecImage *out)
{
    TiffMemory mem = {(unsigned char *)bytes, len, len, 0, 0};
    TIFF *tif = tiff_open_memory(&mem, "r");
    uint32_t width, height, *raster = NULL, y, x;
    if (!tif)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    if (image_idx > UINT16_MAX || !TIFFSetDirectory(tif, (tdir_t)image_idx)) {
        TIFFClose(tif);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width) ||
        !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &height) || width == 0 || height == 0 ||
        width > UINT32_MAX / 3 || (size_t)height > SIZE_MAX / ((size_t)width * 4)) {
        TIFFClose(tif);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    raster = _TIFFmalloc((tmsize_t)((size_t)width * height * 4));
    out->data = malloc((size_t)width * height * 3);
    if (!raster || !out->data) {
        _TIFFfree(raster);
        TIFFClose(tif);
        nvimgcodec_image_reset(out);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    if (!TIFFReadRGBAImageOriented(tif, width, height, raster, ORIENTATION_TOPLEFT, 0)) {
        _TIFFfree(raster);
        TIFFClose(tif);
        nvimgcodec_image_reset(out);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            uint32_t pixel = raster[(size_t)y * width + x];
            size_t dst = ((size_t)y * width + x) * 3;
            out->data[dst] = TIFFGetR(pixel);
            out->data[dst + 1] = TIFFGetG(pixel);
            out->data[dst + 2] = TIFFGetB(pixel);
        }
    }
    _TIFFfree(raster);
    TIFFClose(tif);
    out->width = width;
    out->height = height;
    out->channels = 3;
    out->stride = width * 3;
    out->nbytes = (size_t)height * out->stride;
    return NVIMGCODEC_STATUS_SUCCESS;
}

static int tiff_encode(const unsigned char *rgb, uint32_t width, uint32_t height, uint32_t stride,
                       unsigned char **out_bytes, size_t *out_len)
{
    TiffMemory mem = {NULL, 0, 0, 0, 1};
    TIFF *tif = tiff_open_memory(&mem, "w");
    uint32_t y;
    int ok;
    if (!tif)
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    ok = TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) &&
         TIFFSetField(tif, TIFFTAG_IMAGELENGTH, height) &&
         TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3) &&
         TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) &&
         TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
         TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) &&
         TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
    for (y = 0; ok && y < height; y++)
        ok = TIFFWriteScanline(tif, (void *)(rgb + (size_t)y * stride), y, 0) >= 0;
    TIFFClose(tif);
    if (!ok) {
        free(mem.data);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    *out_bytes = mem.data;
    *out_len = mem.size;
    return NVIMGCODEC_STATUS_SUCCESS;
}
#endif

#ifdef MAINSTREAM_HAVE_TURBOJPEG
static int tj_decode(const unsigned char *jpeg, size_t len, int flags, NvImgCodecImage *out)
{
    tjhandle h;
    int w = 0, ht = 0, subsamp = 0, cs = 0;
    unsigned char *rgb;
    size_t nbytes;

    h = tjInitDecompress();
    if (!h)
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    if (tjDecompressHeader3(h, jpeg, (unsigned long)len, &w, &ht, &subsamp, &cs) != 0) {
        tjDestroy(h);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    /* nvimgcodec_jpeg_info already refused a zero-sized frame. */
    nbytes = (size_t)w * (size_t)ht * 3u;
    rgb = malloc(nbytes);
    if (!rgb) {
        tjDestroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    int tj_flags = 0;
    if (flags & NVIMGCODEC_DECODE_FAST_DCT)
        tj_flags |= TJFLAG_FASTDCT;
    if (flags & NVIMGCODEC_DECODE_FAST_UPSAMPLE)
        tj_flags |= TJFLAG_FASTUPSAMPLE;
    /* The header parsed and the output is sized from it, so a failure here
     * is libjpeg-turbo rejecting the entropy-coded data ("Corrupt JPEG
     * data", "Premature end of JPEG file"): the code stream is bad. */
    if (tjDecompress2(h, jpeg, (unsigned long)len, rgb, w, 0, ht, TJPF_RGB, tj_flags) != 0) {
        free(rgb);
        tjDestroy(h);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    tjDestroy(h);
    out->width = (uint32_t)w;
    out->height = (uint32_t)ht;
    out->channels = 3;
    out->stride = (uint32_t)w * 3u;
    out->data = rgb;
    out->nbytes = nbytes;
    return NVIMGCODEC_STATUS_SUCCESS;
}

static int tj_encode(const unsigned char *rgb, uint32_t width, uint32_t height, uint32_t stride,
                     int quality, int chroma, int flags, unsigned char **out_jpeg, size_t *out_len)
{
    tjhandle h;
    unsigned char *jpeg_buf = NULL;
    size_t jpeg_size = 0;
    unsigned char *copy;
    int subsamp = chroma == 2 ? TJSAMP_444 : (chroma == 1 ? TJSAMP_422 : TJSAMP_420);

#if TURBOJPEG_VERSION_NUMBER >= 3000000
    h = tj3Init(TJINIT_COMPRESS);
    if (!h)
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    if (tj3Set(h, TJPARAM_QUALITY, quality) != 0 || tj3Set(h, TJPARAM_SUBSAMP, subsamp) != 0 ||
        tj3Set(h, TJPARAM_PROGRESSIVE, !!(flags & NVIMGCODEC_ENCODE_PROGRESSIVE)) != 0 ||
        tj3Set(h, TJPARAM_OPTIMIZE, !!(flags & NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN)) != 0 ||
        tj3Compress8(h, rgb, (int)width, (int)stride, (int)height, TJPF_RGB, &jpeg_buf,
                     &jpeg_size) != 0) {
        tj3Free(jpeg_buf);
        tj3Destroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    tj3Destroy(h);
#else
    /* libjpeg-turbo 2.x has no separate TurboJPEG optimize flag. Its
     * progressive compressor always optimizes Huffman tables, so the
     * combined progressive+optimize request is supported. */
    if ((flags & NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN) && !(flags & NVIMGCODEC_ENCODE_PROGRESSIVE))
        return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
    h = tjInitCompress();
    if (!h)
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    unsigned long legacy_size = 0;
    if (tjCompress2(h, rgb, (int)width, (int)stride, (int)height, TJPF_RGB, &jpeg_buf, &legacy_size,
                    subsamp, quality,
                    flags & NVIMGCODEC_ENCODE_PROGRESSIVE ? TJFLAG_PROGRESSIVE : 0) != 0) {
        if (jpeg_buf)
            tjFree(jpeg_buf);
        tjDestroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    tjDestroy(h);
    jpeg_size = legacy_size;
#endif
    copy = malloc(jpeg_size);
    if (!copy) {
#if TURBOJPEG_VERSION_NUMBER >= 3000000
        tj3Free(jpeg_buf);
#else
        tjFree(jpeg_buf);
#endif
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    memcpy(copy, jpeg_buf, jpeg_size);
#if TURBOJPEG_VERSION_NUMBER >= 3000000
    tj3Free(jpeg_buf);
#else
    tjFree(jpeg_buf);
#endif
    *out_jpeg = copy;
    *out_len = (size_t)jpeg_size;
    return NVIMGCODEC_STATUS_SUCCESS;
}
#endif

#ifdef MAINSTREAM_HAVE_GST_JPEG
static pthread_once_t g_gst_once = PTHREAD_ONCE_INIT;

static void gst_init_once(void)
{
    gst_init(NULL, NULL);
}

static void gst_ensure(void)
{
    pthread_once(&g_gst_once, gst_init_once);
}

static int gst_have_factory(const char *name)
{
    GstElementFactory *f;

    gst_ensure();
    f = gst_element_factory_find(name);
    if (!f)
        return 0;
    gst_object_unref(f);
    return 1;
}

/* GStreamer JPEG decoders in nvImageCodec-style priority order: hardware
 * first, then the CPU decoders. */
static const char *const k_gst_jpeg_decoders[] = {"vajpegdec", "jpegdec", "avdec_mjpeg", NULL};

static const char *gst_pick_encoder(void)
{
    static const char *names[] = {"vajpegenc", "jpegenc", "avenc_mjpeg", NULL};
    int i;

    /* Callers return before asking when turbojpeg is forced. */
    if (encoder_is_va())
        return gst_have_factory("vajpegenc") ? "vajpegenc" : NULL;
    for (i = 0; names[i]; i++) {
        if (gst_have_factory(names[i]))
            return names[i];
    }
    return NULL;
}

/* Caps to put in front of the encoder. vajpegenc's sink pad takes NV12 only
 * (system or VA memory), so videoconvert must produce NV12 for it; the
 * other encoders negotiate from RGB themselves. */
static const char *gst_encoder_input_caps(const char *enc_name)
{
    return strcmp(enc_name, "vajpegenc") == 0 ? "video/x-raw,format=NV12 ! " : "";
}

/* jpegenc and vajpegenc have a "quality" property; avenc_mjpeg has none. */
static int gst_encoder_has_quality(const char *enc_name)
{
    return strcmp(enc_name, "jpegenc") == 0 || strcmp(enc_name, "vajpegenc") == 0;
}

static int gst_image_decode_with(const unsigned char *bytes, size_t len, const char *codec,
                                 const char *dec, NvImgCodecImage *out);

/* nvImageCodec tries its decoders in priority order and moves on when one
 * cannot take the image. A VA JPEG decoder has a minimum picture size (VCN
 * JPEG: 64x64) and refuses smaller streams, so in auto mode a JPEG the VA
 * decoder fails on goes to the next GStreamer decoder. Forced VA stays VA. */
static int gst_image_decode(const unsigned char *bytes, size_t len, const char *codec,
                            NvImgCodecImage *out)
{
    if (strcmp(codec, "jpeg") != 0)
        return gst_image_decode_with(bytes, len, codec,
                                     strcmp(codec, "jpeg2k") == 0 ? "openjpegdec" : "pngdec", out);
    if (decoder_is_va())
        return gst_image_decode_with(bytes, len, codec, "vajpegdec", out);
    int st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    for (int i = 0; k_gst_jpeg_decoders[i]; i++) {
        if (!gst_have_factory(k_gst_jpeg_decoders[i]))
            continue;
        st = gst_image_decode_with(bytes, len, codec, k_gst_jpeg_decoders[i], out);
        if (st == NVIMGCODEC_STATUS_SUCCESS || st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES)
            return st;
    }
    return st;
}

static int gst_image_decode_with(const unsigned char *bytes, size_t len, const char *codec,
                                 const char *dec_name, NvImgCodecImage *out)
{
    GError *err = NULL;
    GstElement *pipe = NULL, *src = NULL, *sink = NULL;
    GstSample *sample = NULL;
    GstBuffer *inbuf, *obuf;
    GstCaps *caps;
    GstStructure *st;
    GstMapInfo map;
    GstVideoMeta *vmeta;
    GstStateChangeReturn sr;
    const char *dec;
    char launch[768];
    char input_caps[128];
    gint width = 0, height = 0;
    guint src_stride;
    uint32_t y;
    int rc = NVIMGCODEC_STATUS_EXECUTION_FAILED;

    gst_ensure();
    dec = dec_name;
    if (!gst_have_factory(dec))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!gst_have_factory("videoconvert") || !gst_have_factory("appsrc") ||
        !gst_have_factory("appsink"))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    if (strcmp(codec, "png") == 0) {
        /* The caller checked the signature and that IHDR (24 bytes) is present. */
        uint32_t w, h;
        w = ((uint32_t)bytes[16] << 24) | ((uint32_t)bytes[17] << 16) | ((uint32_t)bytes[18] << 8) |
            bytes[19];
        h = ((uint32_t)bytes[20] << 24) | ((uint32_t)bytes[21] << 16) | ((uint32_t)bytes[22] << 8) |
            bytes[23];
        if (!w || !h || w > INT_MAX / 3 || h > INT_MAX)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
        snprintf(input_caps, sizeof input_caps, "image/png,width=%u,height=%u,framerate=0/1", w, h);
    }
    else if (strcmp(codec, "jpeg2k") == 0) {
        size_t i;
        uint32_t w = 0, h = 0;
        for (i = 4; i + 12 <= len; i++) {
            if (memcmp(bytes + i, "ihdr", 4) == 0) {
                h = ((uint32_t)bytes[i + 4] << 24) | ((uint32_t)bytes[i + 5] << 16) |
                    ((uint32_t)bytes[i + 6] << 8) | bytes[i + 7];
                w = ((uint32_t)bytes[i + 8] << 24) | ((uint32_t)bytes[i + 9] << 16) |
                    ((uint32_t)bytes[i + 10] << 8) | bytes[i + 11];
                break;
            }
        }
        if (!w || !h || w > INT_MAX / 3 || h > INT_MAX)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
        snprintf(input_caps, sizeof input_caps, "image/jp2,width=%u,height=%u,framerate=0/1", w, h);
    }
    else {
        snprintf(input_caps, sizeof input_caps, "image/jpeg");
    }

    if (strcmp(codec, "jpeg") == 0 && gst_have_factory("jpegparse")) {
        snprintf(launch, sizeof launch,
                 "appsrc name=src format=time is-live=false block=true ! "
                 "image/jpeg ! jpegparse ! %s ! videoconvert ! "
                 "video/x-raw,format=RGB ! appsink name=sink sync=false max-buffers=1 drop=false",
                 dec);
    }
    else {
        snprintf(launch, sizeof launch,
                 "appsrc name=src format=time is-live=false block=true ! "
                 "%s ! %s ! videoconvert ! "
                 "video/x-raw,format=RGB ! appsink name=sink sync=false max-buffers=1 drop=false",
                 input_caps, dec);
    }

    pipe = gst_parse_launch(launch, &err);
    if (!pipe) {
        g_clear_error(&err);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    if (!src || !sink)
        goto out;

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE)
        goto out;

    inbuf = gst_buffer_new_allocate(NULL, len, NULL);
    if (!inbuf)
        goto out;
    gst_buffer_fill(inbuf, 0, bytes, len);
    if (gst_app_src_push_buffer(GST_APP_SRC(src), inbuf) != GST_FLOW_OK)
        goto out;
    if (gst_app_src_end_of_stream(GST_APP_SRC(src)) != GST_FLOW_OK)
        goto out;

    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND);
    if (!sample)
        goto out;
    caps = gst_sample_get_caps(sample);
    if (caps) {
        st = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(st, "width", &width);
        gst_structure_get_int(st, "height", &height);
    }
    obuf = gst_sample_get_buffer(sample);
    if (!obuf || width <= 0 || height <= 0)
        goto out;
    if (!gst_buffer_map(obuf, &map, GST_MAP_READ))
        goto out;

    src_stride = (guint)width * 3u;
    vmeta = gst_buffer_get_video_meta(obuf);
    if (vmeta && vmeta->stride[0] > 0)
        src_stride = (guint)vmeta->stride[0];
    else if (height > 0 && map.size >= (gsize)height)
        src_stride = (guint)(map.size / (gsize)height);
    if (src_stride < (guint)width * 3u ||
        map.size < (gsize)(height - 1) * src_stride + (gsize)width * 3u) {
        gst_buffer_unmap(obuf, &map);
        goto out;
    }

    out->width = (uint32_t)width;
    out->height = (uint32_t)height;
    out->channels = 3;
    out->stride = (uint32_t)width * 3u;
    out->nbytes = (size_t)height * out->stride;
    out->data = malloc(out->nbytes);
    if (!out->data) {
        gst_buffer_unmap(obuf, &map);
        goto out;
    }
    for (y = 0; y < (uint32_t)height; y++) {
        const unsigned char *row = map.data + (size_t)y * src_stride;
        memcpy(out->data + (size_t)y * out->stride, row, out->stride);
    }
    gst_buffer_unmap(obuf, &map);
    rc = NVIMGCODEC_STATUS_SUCCESS;

out:
    if (sample)
        gst_sample_unref(sample);
    if (pipe) {
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
    }
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    if (rc != NVIMGCODEC_STATUS_SUCCESS)
        nvimgcodec_image_reset(out);
    return rc;
}

static int gst_image_encode(const unsigned char *rgb, uint32_t width, uint32_t height,
                            uint32_t stride, int quality, const char *codec,
                            unsigned char **out_bytes, size_t *out_len)
{
    GError *err = NULL;
    GstElement *pipe = NULL, *src = NULL, *sink = NULL, *enc = NULL;
    GstSample *sample = NULL;
    GstBuffer *inbuf;
    GstMapInfo map, wmap;
    GstCaps *caps;
    GstStateChangeReturn sr;
    GstVideoInfo info;
    const char *enc_name;
    char launch[768];
    uint32_t y;
    size_t packed = (size_t)width * 3u;
    int rc = NVIMGCODEC_STATUS_EXECUTION_FAILED;

    gst_ensure();
    enc_name = strcmp(codec, "jpeg") == 0
                   ? gst_pick_encoder()
                   : (strcmp(codec, "jpeg2k") == 0 ? "openjpegenc" : "pngenc");
    if (!enc_name)
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!gst_have_factory(enc_name))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!gst_have_factory("videoconvert") || !gst_have_factory("appsrc") ||
        !gst_have_factory("appsink"))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    snprintf(
        launch, sizeof launch,
        "appsrc name=src format=time is-live=false block=true ! "
        "video/x-raw,format=RGB,width=%u,height=%u,framerate=1/1 ! "
        "videoconvert ! %s%s name=enc ! %s appsink name=sink sync=false max-buffers=1 drop=false",
        width, height, gst_encoder_input_caps(enc_name), enc_name,
        strcmp(codec, "jpeg2k") == 0 ? "image/jp2 !" : "");

    pipe = gst_parse_launch(launch, &err);
    if (!pipe) {
        g_clear_error(&err);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    if (!src || !sink)
        goto out;
    if (enc && strcmp(codec, "jpeg2k") == 0) {
        uint32_t smallest = width < height ? width : height;
        int resolutions = 1;
        while (smallest > 1 && resolutions < 6) {
            smallest >>= 1;
            resolutions++;
        }
        g_object_set(enc, "num-resolutions", resolutions, NULL);
    }
    if (enc && gst_encoder_has_quality(enc_name))
        g_object_set(enc, "quality", quality, NULL);

    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGB", "width", G_TYPE_INT,
                               (gint)width, "height", G_TYPE_INT, (gint)height, "framerate",
                               GST_TYPE_FRACTION, 1, 1, NULL);
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE)
        goto out;

    /* Raw video/x-raw RGB rows are 4-byte aligned in GStreamer's default
     * layout; the buffer must use that stride, not the packed row size. */
    if (!gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGB, width, height))
        goto out;
    inbuf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&info), NULL);
    if (!inbuf)
        goto out;
    if (!gst_buffer_map(inbuf, &wmap, GST_MAP_WRITE)) {
        gst_buffer_unref(inbuf);
        goto out;
    }
    memset(wmap.data, 0, wmap.size);
    for (y = 0; y < height; y++)
        memcpy(wmap.data + (size_t)y * (size_t)GST_VIDEO_INFO_PLANE_STRIDE(&info, 0),
               rgb + (size_t)y * stride, packed);
    gst_buffer_unmap(inbuf, &wmap);
    GST_BUFFER_PTS(inbuf) = 0;
    GST_BUFFER_DURATION(inbuf) = GST_SECOND;
    if (gst_app_src_push_buffer(GST_APP_SRC(src), inbuf) != GST_FLOW_OK)
        goto out;
    if (gst_app_src_end_of_stream(GST_APP_SRC(src)) != GST_FLOW_OK)
        goto out;

    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND);
    if (!sample)
        goto out;
    inbuf = gst_sample_get_buffer(sample);
    if (!inbuf || !gst_buffer_map(inbuf, &map, GST_MAP_READ))
        goto out;
    if (map.size < 4) {
        gst_buffer_unmap(inbuf, &map);
        goto out;
    }
    *out_bytes = malloc(map.size);
    if (!*out_bytes) {
        gst_buffer_unmap(inbuf, &map);
        goto out;
    }
    memcpy(*out_bytes, map.data, map.size);
    *out_len = (size_t)map.size;
    gst_buffer_unmap(inbuf, &map);
    rc = NVIMGCODEC_STATUS_SUCCESS;

out:
    if (sample)
        gst_sample_unref(sample);
    if (pipe) {
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
    }
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    if (enc)
        gst_object_unref(enc);
    /* *out_bytes is set only on success, so a failure leaves nothing to free. */
    return rc;
}
#endif

int nvimgcodec_has_turbojpeg(void)
{
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    return 1;
#else
    return 0;
#endif
}

int nvimgcodec_has_vajpegdec(void)
{
#ifdef MAINSTREAM_HAVE_GST_JPEG
    return gst_have_factory("vajpegdec");
#else
    return 0;
#endif
}

int nvimgcodec_has_vajpegenc(void)
{
#ifdef MAINSTREAM_HAVE_GST_JPEG
    return gst_have_factory("vajpegenc");
#else
    return 0;
#endif
}

const char *nvimgcodec_backend(void)
{
    if (decoder_is_va()) {
#ifdef MAINSTREAM_HAVE_GST_JPEG
        return gst_have_factory("vajpegdec") ? "vajpegdec" : "none";
#else
        return "none";
#endif
    }
    if (decoder_is_turbojpeg())
        return nvimgcodec_has_turbojpeg() ? "turbojpeg" : "none";
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    return "turbojpeg";
#else
#ifdef MAINSTREAM_HAVE_GST_JPEG
    for (int i = 0; k_gst_jpeg_decoders[i]; i++)
        if (gst_have_factory(k_gst_jpeg_decoders[i]))
            return k_gst_jpeg_decoders[i];
#endif
    return "none";
#endif
}

const char *nvimgcodec_encoder_backend(void)
{
    if (encoder_is_va()) {
#ifdef MAINSTREAM_HAVE_GST_JPEG
        const char *encoder = gst_pick_encoder();
        return encoder ? encoder : "none";
#else
        return "none";
#endif
    }
    if (encoder_is_turbojpeg())
        return nvimgcodec_has_turbojpeg() ? "turbojpeg" : "none";
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    return "turbojpeg";
#else
#ifdef MAINSTREAM_HAVE_GST_JPEG
    {
        const char *encoder = gst_pick_encoder();
        return encoder ? encoder : "none";
    }
#else
    return "none";
#endif
#endif
}

int nvimgcodec_available(void)
{
    if (decoder_is_va()) {
#ifdef MAINSTREAM_HAVE_GST_JPEG
        return gst_have_factory("vajpegdec");
#else
        return 0;
#endif
    }
    if (decoder_is_turbojpeg())
        return nvimgcodec_has_turbojpeg();
#if defined(MAINSTREAM_HAVE_TURBOJPEG)
    return 1;
#elif defined(MAINSTREAM_HAVE_GST_JPEG)
    for (int i = 0; k_gst_jpeg_decoders[i]; i++)
        if (gst_have_factory(k_gst_jpeg_decoders[i]))
            return 1;
    return 0;
#else
    return 0;
#endif
}

int nvimgcodec_decode_mem_ex(const void *bytes, size_t len, int flags, NvImgCodecImage *out)
{
    const unsigned char *p = bytes;
    int st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    uint32_t w, h;

    if (!bytes || !out || (flags & ~3))
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    memset(out, 0, sizeof *out);
    /* nvImageCodec parses the code stream before any decoder runs, and its
     * JPEG parser reports a corrupt header as BAD_CODESTREAM. Do the same,
     * so the status does not depend on which backend is selected. */
    st = nvimgcodec_jpeg_info(p, len, &w, &h);
    if (st != NVIMGCODEC_STATUS_SUCCESS)
        return st;
    st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

#ifdef MAINSTREAM_HAVE_TURBOJPEG
    int tj_st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!decoder_is_va()) {
        st = tj_st = tj_decode(p, len, flags, out);
        if (st == NVIMGCODEC_STATUS_SUCCESS)
            return st;
    }
#endif
    if (decoder_is_turbojpeg())
        return st;
#ifdef MAINSTREAM_HAVE_GST_JPEG
    if (flags) {
#ifdef MAINSTREAM_HAVE_TURBOJPEG
        if (tj_st == NVIMGCODEC_STATUS_BAD_CODESTREAM)
            return tj_st;
#endif
        return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
    }
    st = gst_image_decode(p, len, "jpeg", out);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
#endif
    if (decoder_is_va())
        return st;
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    /* turbojpeg was tried (and GStreamer, when built) and failed. When
     * libjpeg-turbo rejected the stream, a failed fallback does not make it
     * an execution failure: the stream is still the cause. */
    if (tj_st == NVIMGCODEC_STATUS_BAD_CODESTREAM)
        return tj_st;
    return NVIMGCODEC_STATUS_EXECUTION_FAILED;
#else
    /* Only GStreamer was tried: its status already tells a missing
     * decoder (MISSED_DEPENDENCIES) from a failed decode. */
    return st;
#endif
}

int nvimgcodec_decode_mem(const void *bytes, size_t len, NvImgCodecImage *out)
{
    return nvimgcodec_decode_mem_ex(bytes, len, 0, out);
}

int nvimgcodec_decode_file(const char *path, NvImgCodecImage *out)
{
    unsigned char *buf;
    size_t len = 0;
    int st;

    if (!path || !out)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    memset(out, 0, sizeof *out);
    st = slurp_file(path, &buf, &len);
    if (st != NVIMGCODEC_STATUS_SUCCESS)
        return st;
    /* An empty file holds no code stream. */
    if (!len)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    st = nvimgcodec_decode_mem(buf, len, out);
    free(buf);
    return st;
}

int nvimgcodec_encode_rgb_ex(const unsigned char *rgb, uint32_t width, uint32_t height,
                             uint32_t stride, int quality, int chroma, int flags,
                             unsigned char **out_jpeg, size_t *out_len)
{
    int st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    if (!rgb || !out_jpeg || !out_len || width == 0 || height == 0 || width > INT_MAX / 3 ||
        height > INT_MAX || chroma < 0 || chroma > 2 || (flags & ~3))
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    *out_jpeg = NULL;
    *out_len = 0;
    if (stride == 0)
        stride = width * 3u;
    if (stride < width * 3u)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    quality = clamp_quality(quality);

#ifdef MAINSTREAM_HAVE_TURBOJPEG
    if (!encoder_is_va()) {
        st = tj_encode(rgb, width, height, stride, quality, chroma, flags, out_jpeg, out_len);
        if (st == NVIMGCODEC_STATUS_SUCCESS)
            return st;
    }
#endif
    if (encoder_is_turbojpeg())
        return st;
#ifdef MAINSTREAM_HAVE_GST_JPEG
    if (flags || chroma != 0)
        return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
    st = gst_image_encode(rgb, width, height, stride, quality, "jpeg", out_jpeg, out_len);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
#endif
    if (encoder_is_va())
        return st;
#ifdef MAINSTREAM_HAVE_TURBOJPEG
#ifndef MAINSTREAM_HAVE_GST_JPEG
    /* Without a GStreamer fallback, turbojpeg's unsupported-option status
     * stands. With one, unsupported options returned above. */
    if (st == NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED)
        return st;
#endif
    return NVIMGCODEC_STATUS_EXECUTION_FAILED;
#else
    return st;
#endif
}

int nvimgcodec_encode_rgb(const unsigned char *rgb, uint32_t width, uint32_t height,
                          uint32_t stride, int quality, unsigned char **out_jpeg, size_t *out_len)
{
    return nvimgcodec_encode_rgb_ex(rgb, width, height, stride, quality, 0, 0, out_jpeg, out_len);
}

int nvimgcodec_decode_mem_format_ex(const void *bytes, size_t len, int format, uint32_t image_idx,
                                    NvImgCodecImage *out)
{
    const unsigned char *p = bytes;
    if (!bytes || !out)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    if (image_idx && format != NVIMGCODEC_FORMAT_TIFF)
        return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
    if (format == NVIMGCODEC_FORMAT_JPEG)
        return nvimgcodec_decode_mem(bytes, len, out);
    memset(out, 0, sizeof *out);
    if (format == NVIMGCODEC_FORMAT_TIFF) {
        if (len < 4 || !((memcmp(p, "II*\0", 4) == 0) || (memcmp(p, "MM\0*", 4) == 0)))
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
#ifdef MAINSTREAM_HAVE_TIFF
        return tiff_decode(p, len, image_idx, out);
#else
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
#endif
    }
    if (format == NVIMGCODEC_FORMAT_JPEG2K) {
        if (len < 12 || memcmp(p + 4, "jP  ", 4) != 0)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
#ifdef MAINSTREAM_HAVE_GST_JPEG
        return gst_image_decode(p, len, "jpeg2k", out);
#else
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
#endif
    }
    if (format == NVIMGCODEC_FORMAT_PNG) {
        if (len < 24 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0)
            return NVIMGCODEC_STATUS_BAD_CODESTREAM;
#ifdef MAINSTREAM_HAVE_GST_JPEG
        return gst_image_decode(p, len, "png", out);
#else
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
#endif
    }
    return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
}

int nvimgcodec_decode_mem_format(const void *bytes, size_t len, int format, NvImgCodecImage *out)
{
    return nvimgcodec_decode_mem_format_ex(bytes, len, format, 0, out);
}

int nvimgcodec_encode_rgb_format(const unsigned char *rgb, uint32_t width, uint32_t height,
                                 uint32_t stride, int format, unsigned char **out_bytes,
                                 size_t *out_len)
{
    if (!rgb || !out_bytes || !out_len || width == 0 || height == 0 || width > INT_MAX / 3 ||
        height > INT_MAX)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    *out_bytes = NULL;
    *out_len = 0;
    if (stride == 0)
        stride = width * 3;
    if (stride < width * 3)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    if (format == NVIMGCODEC_FORMAT_JPEG)
        return nvimgcodec_encode_rgb(rgb, width, height, stride, 90, out_bytes, out_len);
    if (format == NVIMGCODEC_FORMAT_TIFF) {
#ifdef MAINSTREAM_HAVE_TIFF
        return tiff_encode(rgb, width, height, stride, out_bytes, out_len);
#else
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
#endif
    }
    if (format == NVIMGCODEC_FORMAT_JPEG2K || format == NVIMGCODEC_FORMAT_PNG) {
#ifdef MAINSTREAM_HAVE_GST_JPEG
        return gst_image_encode(rgb, width, height, stride, 90,
                                format == NVIMGCODEC_FORMAT_JPEG2K ? "jpeg2k" : "png", out_bytes,
                                out_len);
#else
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
#endif
    }
    return NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED;
}
