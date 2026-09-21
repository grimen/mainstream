/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * JPEG decode/encode for the nvImageCodec job on AMD: libjpeg-turbo and/or
 * GStreamer vajpegdec/vajpegenc (jpegdec/jpegenc fallback). Does not load
 * CUDA nvJPEG / nvJPEG2k / nvTIFF extras.
 */
#include "nvimgcodec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

#ifdef MAINSTREAM_HAVE_GST_JPEG
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <pthread.h>
#endif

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
        if (m == 0xc0 || m == 0xc1 || m == 0xc2 || m == 0xc3) {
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

static unsigned char *slurp_file(const char *path, size_t *len)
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

#ifdef MAINSTREAM_HAVE_TURBOJPEG
static int tj_decode(const unsigned char *jpeg, size_t len, NvImgCodecImage *out)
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
    if (w <= 0 || ht <= 0) {
        tjDestroy(h);
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    }
    nbytes = (size_t)w * (size_t)ht * 3u;
    rgb = malloc(nbytes);
    if (!rgb) {
        tjDestroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    if (tjDecompress2(h, jpeg, (unsigned long)len, rgb, w, 0, ht, TJPF_RGB, 0) != 0) {
        free(rgb);
        tjDestroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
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
                     int quality, unsigned char **out_jpeg, size_t *out_len)
{
    tjhandle h;
    unsigned char *jpeg_buf = NULL;
    unsigned long jpeg_size = 0;
    unsigned char *copy;

    h = tjInitCompress();
    if (!h)
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    if (tjCompress2(h, rgb, (int)width, (int)stride, (int)height, TJPF_RGB, &jpeg_buf, &jpeg_size,
                    TJSAMP_420, quality, 0) != 0) {
        if (jpeg_buf)
            tjFree(jpeg_buf);
        tjDestroy(h);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    tjDestroy(h);
    copy = malloc(jpeg_size);
    if (!copy) {
        tjFree(jpeg_buf);
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    }
    memcpy(copy, jpeg_buf, jpeg_size);
    tjFree(jpeg_buf);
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

static const char *gst_pick_decoder(void)
{
    static const char *names[] = {"vajpegdec", "jpegdec", "avdec_mjpeg", NULL};
    int i;

    for (i = 0; names[i]; i++) {
        if (gst_have_factory(names[i]))
            return names[i];
    }
    return NULL;
}

static const char *gst_pick_encoder(void)
{
    static const char *names[] = {"vajpegenc", "jpegenc", "avenc_mjpeg", NULL};
    int i;

    for (i = 0; names[i]; i++) {
        if (gst_have_factory(names[i]))
            return names[i];
    }
    return NULL;
}

static int gst_jpeg_decode(const unsigned char *jpeg, size_t len, NvImgCodecImage *out)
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
    gint width = 0, height = 0;
    guint src_stride;
    uint32_t y;
    int rc = NVIMGCODEC_STATUS_EXECUTION_FAILED;

    gst_ensure();
    dec = gst_pick_decoder();
    if (!dec)
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!gst_have_factory("videoconvert") || !gst_have_factory("appsrc") ||
        !gst_have_factory("appsink"))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    if (gst_have_factory("jpegparse")) {
        snprintf(launch, sizeof launch,
                 "appsrc name=src format=time is-live=false block=true ! "
                 "image/jpeg ! jpegparse ! %s ! videoconvert ! "
                 "video/x-raw,format=RGB ! appsink name=sink sync=false max-buffers=1 drop=false",
                 dec);
    }
    else {
        snprintf(launch, sizeof launch,
                 "appsrc name=src format=time is-live=false block=true ! "
                 "image/jpeg ! %s ! videoconvert ! "
                 "video/x-raw,format=RGB ! appsink name=sink sync=false max-buffers=1 drop=false",
                 dec);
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
    gst_buffer_fill(inbuf, 0, jpeg, len);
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

static int gst_jpeg_encode(const unsigned char *rgb, uint32_t width, uint32_t height,
                           uint32_t stride, int quality, unsigned char **out_jpeg, size_t *out_len)
{
    GError *err = NULL;
    GstElement *pipe = NULL, *src = NULL, *sink = NULL, *enc = NULL;
    GstSample *sample = NULL;
    GstBuffer *inbuf;
    GstMapInfo map, wmap;
    GstCaps *caps;
    GstStateChangeReturn sr;
    const char *enc_name;
    char launch[768];
    uint32_t y;
    size_t packed = (size_t)width * 3u;
    int rc = NVIMGCODEC_STATUS_EXECUTION_FAILED;

    gst_ensure();
    enc_name = gst_pick_encoder();
    if (!enc_name)
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    if (!gst_have_factory("videoconvert") || !gst_have_factory("appsrc") ||
        !gst_have_factory("appsink"))
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    snprintf(launch, sizeof launch,
             "appsrc name=src format=time is-live=false block=true ! "
             "video/x-raw,format=RGB,width=%u,height=%u,framerate=1/1 ! "
             "videoconvert ! %s name=enc ! appsink name=sink sync=false max-buffers=1 drop=false",
             width, height, enc_name);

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
    if (enc && gst_have_factory("jpegenc") && strcmp(enc_name, "jpegenc") == 0)
        g_object_set(enc, "quality", quality, NULL);

    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGB", "width", G_TYPE_INT,
                               (gint)width, "height", G_TYPE_INT, (gint)height, "framerate",
                               GST_TYPE_FRACTION, 1, 1, NULL);
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE)
        goto out;

    inbuf = gst_buffer_new_allocate(NULL, (gsize)height * packed, NULL);
    if (!inbuf)
        goto out;
    if (!gst_buffer_map(inbuf, &wmap, GST_MAP_WRITE)) {
        gst_buffer_unref(inbuf);
        goto out;
    }
    for (y = 0; y < height; y++)
        memcpy(wmap.data + (size_t)y * packed, rgb + (size_t)y * stride, packed);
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
    *out_jpeg = malloc(map.size);
    if (!*out_jpeg) {
        gst_buffer_unmap(inbuf, &map);
        goto out;
    }
    memcpy(*out_jpeg, map.data, map.size);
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
    if (rc != NVIMGCODEC_STATUS_SUCCESS && out_jpeg && *out_jpeg) {
        free(*out_jpeg);
        *out_jpeg = NULL;
        if (out_len)
            *out_len = 0;
    }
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

const char *nvimgcodec_backend(void)
{
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    return "turbojpeg";
#else
#ifdef MAINSTREAM_HAVE_GST_JPEG
    gst_ensure();
    if (gst_have_factory("vajpegdec"))
        return "vajpegdec";
    if (gst_have_factory("jpegdec"))
        return "jpegdec";
    if (gst_have_factory("avdec_mjpeg"))
        return "avdec_mjpeg";
#endif
    return "none";
#endif
}

int nvimgcodec_available(void)
{
    if (nvimgcodec_has_turbojpeg())
        return 1;
#ifdef MAINSTREAM_HAVE_GST_JPEG
    return gst_pick_decoder() != NULL;
#else
    return 0;
#endif
}

int nvimgcodec_decode_mem(const void *bytes, size_t len, NvImgCodecImage *out)
{
    const unsigned char *p = bytes;
    int st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    if (!bytes || !out)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    memset(out, 0, sizeof *out);
    if (len < 4)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;
    if (p[0] != 0xff || p[1] != 0xd8)
        return NVIMGCODEC_STATUS_BAD_CODESTREAM;

#ifdef MAINSTREAM_HAVE_TURBOJPEG
    st = tj_decode(p, len, out);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
#endif
#ifdef MAINSTREAM_HAVE_GST_JPEG
    st = gst_jpeg_decode(p, len, out);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
    if (st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES && !nvimgcodec_has_turbojpeg())
        return st;
#endif
    if (!nvimgcodec_available())
        return NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    return NVIMGCODEC_STATUS_EXECUTION_FAILED;
}

int nvimgcodec_decode_file(const char *path, NvImgCodecImage *out)
{
    unsigned char *buf;
    size_t len = 0;
    int st;

    if (!path || !out)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    buf = slurp_file(path, &len);
    if (!buf)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    st = nvimgcodec_decode_mem(buf, len, out);
    free(buf);
    return st;
}

int nvimgcodec_encode_rgb(const unsigned char *rgb, uint32_t width, uint32_t height,
                          uint32_t stride, int quality, unsigned char **out_jpeg, size_t *out_len)
{
    int st = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;

    if (!rgb || !out_jpeg || !out_len || width == 0 || height == 0)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    *out_jpeg = NULL;
    *out_len = 0;
    if (stride == 0)
        stride = width * 3u;
    if (stride < width * 3u)
        return NVIMGCODEC_STATUS_INVALID_PARAMETER;
    quality = clamp_quality(quality);

#ifdef MAINSTREAM_HAVE_TURBOJPEG
    st = tj_encode(rgb, width, height, stride, quality, out_jpeg, out_len);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
#endif
#ifdef MAINSTREAM_HAVE_GST_JPEG
    st = gst_jpeg_encode(rgb, width, height, stride, quality, out_jpeg, out_len);
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        return st;
#endif
    if (nvimgcodec_has_turbojpeg())
        return NVIMGCODEC_STATUS_EXECUTION_FAILED;
    return st;
}
