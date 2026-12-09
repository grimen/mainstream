/* SPDX-License-Identifier: Apache-2.0 */
/* Eligibility probe, not a CPU timing gate: the public context selects GPU 0.
 * Validate one SYSTEM RGBA frame before proposing a reference workload. */
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <jpeglib.h>
static const char *perf_names[] = {"nvds_obj_enc_create_context", "nvds_obj_enc_destroy_context",
                                   "nvds_obj_enc_finish", "nvds_obj_enc_process"};
static const int perf_serial = 1;
struct perf_fixture {
    NvDsObjEncCtxHandle ctx;
    NvBufSurface *surface;
    NvDsFrameMeta frame;
    NvDsObjectMeta object;
    NvDsObjEncUsrArgs args;
    bool ok;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    memset(f, 0, sizeof(*f));
    f->args.quality = 75;
    f->args.isFrame = true;
    f->args.saveImg = true;
    snprintf(f->args.fileNameImg, FILE_NAME_SIZE, "/tmp/interface-objenc.jpg");
    if (which == 0)
        return;
    f->ctx = nvds_obj_enc_create_context(0);
    assert(f->ctx);
    if (which != 2 && which != 3)
        return;
    NvBufSurfaceCreateParams params;
    memset(&params, 0, sizeof params);
    params.width = 32;
    params.height = 24;
    params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    assert(!NvBufSurfaceCreate(&f->surface, 1, &params) && f->surface);
    f->surface->numFilled = 1;
    assert(f->surface->surfaceList[0].dataPtr);
    memset(f->surface->surfaceList[0].dataPtr, 0x3c,
           (size_t)f->surface->surfaceList[0].pitch * f->surface->surfaceList[0].height);
    f->frame.source_frame_width = f->frame.pipeline_width = 32;
    f->frame.source_frame_height = f->frame.pipeline_height = 24;
    f->frame.num_surfaces_per_frame = 1;
    f->frame.frame_num = 1;
    f->object.rect_params.width = 32;
    f->object.rect_params.height = 24;
    if (which == 2)
        assert(nvds_obj_enc_process(f->ctx, &f->args, f->surface, &f->object, &f->frame));
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->ctx = nvds_obj_enc_create_context(0);
            break;
        case 1:
            nvds_obj_enc_destroy_context(f->ctx);
            f->ctx = NULL;
            break;
        case 2:
            nvds_obj_enc_finish(f->ctx);
            break;
        case 3:
            f->ok = nvds_obj_enc_process(f->ctx, &f->args, f->surface, &f->object, &f->frame);
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    if (which == 0)
        assert(f->ctx);
    if (which == 1)
        assert(!f->ctx);
    if (which == 2 || which == 3) {
        if (which == 3) {
            assert(f->ok);
            nvds_obj_enc_finish(f->ctx);
        }
        FILE *file = fopen(f->args.fileNameImg, "rb");
        assert(file);
        struct jpeg_decompress_struct jpeg;
        struct jpeg_error_mgr error;
        jpeg.err = jpeg_std_error(&error);
        jpeg_create_decompress(&jpeg);
        jpeg_stdio_src(&jpeg, file);
        assert(jpeg_read_header(&jpeg, TRUE) == JPEG_HEADER_OK);
        jpeg.out_color_space = JCS_RGB;
        assert(jpeg_start_decompress(&jpeg));
        assert(jpeg.output_width == 32 && jpeg.output_height == 24 && jpeg.output_components == 3);
        unsigned char pixels[32 * 3];
        JSAMPROW scanline = pixels;
        while (jpeg.output_scanline < jpeg.output_height) {
            assert(jpeg_read_scanlines(&jpeg, &scanline, 1) == 1);
            for (unsigned i = 0; i < sizeof pixels; ++i)
                assert(pixels[i] >= 56 && pixels[i] <= 64);
        }
        assert(jpeg_finish_decompress(&jpeg));
        jpeg_destroy_decompress(&jpeg);
        fclose(file);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    if (f->ctx)
        nvds_obj_enc_destroy_context(f->ctx);
    if (f->surface)
        NvBufSurfaceDestroy(f->surface);
    unlink(f->args.fileNameImg);
}
#include "bench_driver.h"
