/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public nvds_obj_encode.h contract tests: output JPEG, crop, scale, metadata. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <glob.h>
#include <math.h>
#include <jpeglib.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                           \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static void dimensions(const NvDsObjEncOutParams *out, unsigned *w, unsigned *h)
{
    struct jpeg_decompress_struct c = {0};
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, out->outBuffer, (unsigned long)out->outLen);
    CHECK(jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK);
    *w = c.image_width;
    *h = c.image_height;
    jpeg_destroy_decompress(&c);
}

static unsigned jpeg_quant(const NvDsObjEncOutParams *out)
{
    struct jpeg_decompress_struct c = {0};
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, out->outBuffer, (unsigned long)out->outLen);
    CHECK(jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK);
    CHECK(c.quant_tbl_ptrs[0]);
    unsigned q = c.quant_tbl_ptrs[0]->quantval[0];
    jpeg_destroy_decompress(&c);
    return q;
}

static void sample_rgb(const NvDsObjEncOutParams *out, unsigned x, unsigned y, uint8_t rgb[3])
{
    struct jpeg_decompress_struct c = {0};
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, out->outBuffer, (unsigned long)out->outLen);
    CHECK(jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK);
    c.out_color_space = JCS_RGB;
    CHECK(jpeg_start_decompress(&c));
    CHECK(x < c.output_width && y < c.output_height && c.output_components == 3);
    uint8_t *row = malloc((size_t)c.output_width * 3);
    CHECK(row);
    while (c.output_scanline <= y) {
        JSAMPROW ptr = row;
        CHECK(jpeg_read_scanlines(&c, &ptr, 1) == 1);
    }
    memcpy(rgb, row + x * 3, 3);
    while (c.output_scanline < c.output_height) {
        JSAMPROW ptr = row;
        CHECK(jpeg_read_scanlines(&c, &ptr, 1) == 1);
    }
    CHECK(jpeg_finish_decompress(&c));
    jpeg_destroy_decompress(&c);
    free(row);
}

static NvDsUserMeta *single_meta(GList *list)
{
    CHECK(list != NULL && list->next == NULL);
    NvDsUserMeta *m = list->data;
    CHECK(m && m->base_meta.meta_type == NVDS_CROP_IMAGE_META);
    NvDsObjEncOutParams *out = m->user_meta_data;
    CHECK(out && out->outBuffer && out->outLen > 4);
    CHECK(out->outBuffer[0] == 0xff && out->outBuffer[1] == 0xd8);
    CHECK(out->outBuffer[out->outLen - 2] == 0xff && out->outBuffer[out->outLen - 1] == 0xd9);
    CHECK(m->base_meta.copy_func && m->base_meta.release_func);
    return m;
}

static NvBufSurface *rgb_surface(unsigned width, unsigned height, NvBufSurfaceColorFormat format)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams cp = {0};
    cp.width = width;
    cp.height = height;
    cp.memType = NVBUF_MEM_SYSTEM;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = format;
    CHECK(NvBufSurfaceCreate(&s, 1, &cp) == 0);
    s->numFilled = 1;
    return s;
}

static long file_size(const char *name)
{
    FILE *file = fopen(name, "rb");
    if (!file)
        return -1;
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long size = ftell(file);
    fclose(file);
    return size;
}

/* Arguments outside the header's contract, and surfaces the encoder cannot
 * read, are refused by process with false and nothing attached or written. */
static void rejected_inputs(NvDsObjEncCtxHandle ctx)
{
    NvBufSurface *s = rgb_surface(32, 24, NVBUF_COLOR_FORMAT_RGB);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    obj->rect_params = (NvOSD_RectParams){.left = 4, .top = 2, .width = 12, .height = 10};

    NvDsObjEncUsrArgs args = {0};
    args.attachUsrMeta = true;
    args.quality = 80;
    /* Sanity: the base object request is accepted. */
    CHECK(nvds_obj_enc_process(ctx, &args, s, obj, frame));
    nvds_obj_enc_finish(ctx);
    single_meta(obj->obj_user_meta_list);
    nvds_remove_user_meta_from_object(obj, obj->obj_user_meta_list->data);

    /* Object mode needs an object; frame metadata is always required. */
    CHECK(!nvds_obj_enc_process(ctx, &args, s, NULL, frame));
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, NULL));
    /* Neither saveImg nor attachUsrMeta asks for any output. */
    args.attachUsrMeta = false;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.attachUsrMeta = true;
    /* JPEG quality is a 0..100 scale. */
    args.quality = -1;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.quality = 101;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.quality = 80;
    /* batch_id must name a filled surface of the batch. */
    frame->batch_id = 1;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    frame->batch_id = 0;
    /* A pointer to pixels instead of a descriptor, as an application gets from
     * mapping a host-memory batch, is refused. 16 is black luma. */
    uint64_t pixels[1024];
    memset(pixels, 16, sizeof(pixels));
    CHECK(!nvds_obj_enc_process(ctx, &args, (NvBufSurface *)(void *)pixels, obj, frame));
    /* numFilled counts filled surfaces, so it cannot exceed batchSize. */
    NvBufSurface overfilled = *s;
    overfilled.numFilled = overfilled.batchSize + 1;
    CHECK(!nvds_obj_enc_process(ctx, &args, &overfilled, obj, frame));
    /* NVDS_CROP_IMAGE_META needs a batch to draw user metadata from. */
    NvDsFrameMeta orphan = *frame;
    orphan.base_meta.batch_meta = NULL;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, &orphan));
    /* fileNameImg is a C string of at most FILE_NAME_SIZE bytes. */
    args.saveImg = true;
    memset(args.fileNameImg, 'x', FILE_NAME_SIZE);
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.fileNameImg[0] = 0;
    args.saveImg = false;
    /* The object rectangle must be a real area inside the frame. */
    NvOSD_RectParams good = obj->rect_params;
    NvOSD_RectParams bad[] = {
        {.left = NAN, .top = 2, .width = 12, .height = 10},
        {.left = 4, .top = 2, .width = INFINITY, .height = 10},
        {.left = -1, .top = 2, .width = 12, .height = 10},
        {.left = 4, .top = -1, .width = 12, .height = 10},
        {.left = 4, .top = 2, .width = 0.5f, .height = 10},
        {.left = 4, .top = 2, .width = 12, .height = 0},
        {.left = 32, .top = 2, .width = 1, .height = 1},
        {.left = 4, .top = 24, .width = 1, .height = 1},
        {.left = 4, .top = 2, .width = 29, .height = 10},
        {.left = 4, .top = 2, .width = 12, .height = 23},
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        obj->rect_params = bad[i];
        CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    }
    obj->rect_params = good;
    /* Scaled dimensions are positive and do not exceed the frame. */
    args.scaleImg = true;
    args.scaledWidth = 0;
    args.scaledHeight = 5;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.scaledWidth = 5;
    args.scaledHeight = 0;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.scaledHeight = 25;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    args.scaleImg = false;
    args.scaledHeight = 0;
    args.scaledWidth = 0;
    /* A surface entry without dimensions has nothing to encode. */
    s->surfaceList[0].width = 0;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    s->surfaceList[0].width = 32;
    /* A surface whose plane description disagrees with its format cannot be
     * read: an extra plane, or a row wider than its pitch. */
    s->surfaceList[0].planeParams.num_planes = 2;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    s->surfaceList[0].planeParams.num_planes = 1;
    uint32_t pitch = s->surfaceList[0].planeParams.pitch[0];
    s->surfaceList[0].planeParams.pitch[0] = 8;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    s->surfaceList[0].planeParams.pitch[0] = pitch;
    /* A colour format outside NvBufSurfaceColorFormat cannot be staged. */
    NvBufSurfaceColorFormat format = s->surfaceList[0].colorFormat;
    s->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_LAST;
    CHECK(!nvds_obj_enc_process(ctx, &args, s, obj, frame));
    s->surfaceList[0].colorFormat = format;
    nvds_obj_enc_finish(ctx);
    CHECK(obj->obj_user_meta_list == NULL && frame->frame_user_meta_list == NULL);

    /* UYVY is not among the documented input formats. */
    NvBufSurface *uyvy = rgb_surface(16, 8, NVBUF_COLOR_FORMAT_UYVY);
    args.isFrame = true;
    CHECK(!nvds_obj_enc_process(ctx, &args, uyvy, NULL, frame));
    CHECK(frame->frame_user_meta_list == NULL);
    CHECK(NvBufSurfaceDestroy(uyvy) == 0);

    /* Generated names: the object type is a file-name-safe token and an
     * object without a label still gets a name. */
    args.isFrame = false;
    args.attachUsrMeta = false;
    args.saveImg = true;
    args.objNum = 4;
    frame->frame_num = 7;
    frame->source_id = 1;
    strcpy(obj->obj_label, "car/1 x");
    CHECK(nvds_obj_enc_process(ctx, &args, s, obj, frame));
    obj->obj_label[0] = 0;
    CHECK(nvds_obj_enc_process(ctx, &args, s, obj, frame));
    nvds_obj_enc_finish(ctx);
    /* Both files land in the working directory under the generated
     * convention; a label never redirects the output path. */
    glob_t found;
    CHECK(glob("7_1_4_*_12x10.jpg", 0, NULL, &found) == 0);
    CHECK(found.gl_pathc == 2);
    for (size_t i = 0; i < found.gl_pathc; i++) {
        CHECK(strchr(found.gl_pathv[i], '/') == NULL);
        CHECK(file_size(found.gl_pathv[i]) > 4);
        remove(found.gl_pathv[i]);
    }
    globfree(&found);

    /* Unwritable outputs fail the save but not the attached metadata. */
    args.attachUsrMeta = true;
    strcpy(args.fileNameImg, "obj_encode_missing_dir/x.jpg");
    CHECK(nvds_obj_enc_process(ctx, &args, s, obj, frame));
    strcpy(args.fileNameImg, "/dev/full");
    CHECK(nvds_obj_enc_process(ctx, &args, s, obj, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(g_list_length(obj->obj_user_meta_list) == 2);
    for (GList *l = obj->obj_user_meta_list; l; l = l->next) {
        NvDsObjEncOutParams *out = ((NvDsUserMeta *)l->data)->user_meta_data;
        CHECK(out && out->outLen > 4 && out->outBuffer[0] == 0xff && out->outBuffer[1] == 0xd8);
    }
    while (obj->obj_user_meta_list)
        nvds_remove_user_meta_from_object(obj, obj->obj_user_meta_list->data);

    nvds_destroy_batch_meta(batch);
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

/* JPEG cannot represent an image taller than 65500 rows: the queued encode
 * fails, finish still returns, and the metadata carries no bytes. */
static void unencodable_frame(NvDsObjEncCtxHandle ctx)
{
    NvBufSurface *tall = rgb_surface(1, 65501, NVBUF_COLOR_FORMAT_GRAY8);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjEncUsrArgs args = {0};
    args.attachUsrMeta = true;
    args.isFrame = true;
    CHECK(nvds_obj_enc_process(ctx, &args, tall, NULL, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(frame->frame_user_meta_list && !frame->frame_user_meta_list->next);
    NvDsUserMeta *m = frame->frame_user_meta_list->data;
    CHECK(m->base_meta.meta_type == NVDS_CROP_IMAGE_META);
    NvDsObjEncOutParams *out = m->user_meta_data;
    CHECK(out && !out->outBuffer && !out->outLen);
    nvds_destroy_batch_meta(batch);
    CHECK(NvBufSurfaceDestroy(tall) == 0);
}

int main(void)
{
    NvDsObjEncCtxHandle checks = nvds_obj_enc_create_context(0);
    CHECK(checks);
    rejected_inputs(checks);
    unencodable_frame(checks);
    nvds_obj_enc_destroy_context(checks);

    NvBufSurface *surface = NULL;
    NvBufSurfaceCreateParams cp = {0};
    cp.width = 32;
    cp.height = 24;
    cp.memType = NVBUF_MEM_SYSTEM;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    CHECK(NvBufSurfaceCreate(&surface, 2, &cp) == 0);
    CHECK(NvBufSurfaceMap(surface, 0, 0, NVBUF_MAP_READ_WRITE) == 0);
    uint8_t *pixels = surface->surfaceList[0].mappedAddr.addr[0];
    unsigned pitch = surface->surfaceList[0].planeParams.pitch[0];
    for (unsigned y = 0; y < cp.height; y++)
        for (unsigned x = 0; x < cp.width; x++) {
            uint8_t *p = pixels + y * pitch + x * 3;
            p[0] = x < 16 ? 240 : 10;
            p[1] = y < 12 ? 180 : 20;
            p[2] = 30;
        }
    CHECK(NvBufSurfaceUnMap(surface, 0, 0) == 0);

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    CHECK(batch);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    CHECK(frame);
    frame->batch_id = 0;
    frame->frame_num = 5;
    frame->source_id = 2;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    CHECK(obj);
    obj->rect_params.left = 4;
    obj->rect_params.top = 2;
    obj->rect_params.width = 12;
    obj->rect_params.height = 10;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);

    NvDsObjEncCtxHandle ctx = nvds_obj_enc_create_context(0);
    CHECK(ctx);
    NvDsObjEncUsrArgs args = {0};
    args.attachUsrMeta = true;
    args.isFrame = true;
    args.quality = 80;
    CHECK(!nvds_obj_enc_process(NULL, &args, surface, NULL, frame));
    CHECK(!nvds_obj_enc_process(ctx, NULL, surface, NULL, frame));
    CHECK(!nvds_obj_enc_process(ctx, &args, NULL, NULL, frame));
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    NvDsUserMeta *m = single_meta(frame->frame_user_meta_list);
    unsigned w, h;
    dimensions(m->user_meta_data, &w, &h);
    CHECK(w == 32 && h == 24);
    uint8_t color[3];
    sample_rgb(m->user_meta_data, 8, 6, color);
    CHECK(color[0] > 180 && color[1] > 110);
    sample_rgb(m->user_meta_data, 26, 18, color);
    CHECK(color[0] < 100 && color[1] < 100);

    args.isFrame = false;
    args.scaleImg = true;
    args.scaledWidth = 6;
    args.scaledHeight = 5;
    CHECK(nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    nvds_obj_enc_finish(ctx);
    m = single_meta(obj->obj_user_meta_list);
    dimensions(m->user_meta_data, &w, &h);
    CHECK(w == 6 && h == 5);
    sample_rgb(m->user_meta_data, 2, 2, color);
    CHECK(color[0] > 180 && color[1] > 110);
    obj->rect_params.left = 31;
    CHECK(!nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    obj->rect_params.left = 4;
    args.scaledWidth = 33;
    CHECK(!nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    args.scaledWidth = 6;
    NvDsObjEncOutParams *orig = m->user_meta_data;
    NvDsObjEncOutParams *copy = m->base_meta.copy_func(m, NULL);
    CHECK(copy && copy != orig && copy->outBuffer != orig->outBuffer);
    CHECK(copy->outLen == orig->outLen);
    CHECK(memcmp(copy->outBuffer, orig->outBuffer, (size_t)orig->outLen) == 0);
    NvDsUserMeta copy_meta = {0};
    copy_meta.user_meta_data = copy;
    m->base_meta.release_func(&copy_meta, NULL);

    args.scaleImg = false;
    args.scaledWidth = 0;
    args.scaledHeight = 0;
    args.attachUsrMeta = false;
    args.saveImg = true;
    strcpy(args.fileNameImg, "obj_encode_contract.jpg");
    CHECK(nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    nvds_obj_enc_finish(ctx);
    FILE *file = fopen(args.fileNameImg, "rb");
    CHECK(file);
    CHECK(fgetc(file) == 0xff && fgetc(file) == 0xd8);
    fclose(file);
    remove(args.fileNameImg);
    args.fileNameImg[0] = 0;
    args.objNum = 3;
    strcpy(obj->obj_label, "TEST");
    CHECK(nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    nvds_obj_enc_finish(ctx);
    file = fopen("5_2_3_TEST_12x10.jpg", "rb");
    CHECK(file);
    CHECK(fgetc(file) == 0xff && fgetc(file) == 0xd8);
    fclose(file);
    remove("5_2_3_TEST_12x10.jpg");
    CHECK(obj->obj_user_meta_list && obj->obj_user_meta_list->next == NULL);

    /* The header permits repeated nonblocking process calls before finish. */
    args.saveImg = false;
    args.attachUsrMeta = true;
    args.isFrame = true;
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(g_list_length(frame->frame_user_meta_list) == 3);

    /* A second public surface format must convert to decodable RGB JPEG. */
    NvBufSurface *nv12 = NULL;
    cp.width = 16;
    cp.height = 16;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    CHECK(NvBufSurfaceCreate(&nv12, 1, &cp) == 0);
    CHECK(NvBufSurfaceMap(nv12, 0, -1, NVBUF_MAP_READ_WRITE) == 0);
    NvBufSurfaceParams *sp = &nv12->surfaceList[0];
    for (unsigned y = 0; y < 16; y++)
        memset((uint8_t *)sp->mappedAddr.addr[0] + y * sp->planeParams.pitch[0], 128, 16);
    for (unsigned y = 0; y < 8; y++)
        memset((uint8_t *)sp->mappedAddr.addr[1] + y * sp->planeParams.pitch[1], 128, 16);
    CHECK(NvBufSurfaceUnMap(nv12, 0, -1) == 0);
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
    CHECK(nvds_obj_enc_process(ctx, &args, nv12, NULL, frame));
    nvds_obj_enc_finish(ctx);
    m = single_meta(frame->frame_user_meta_list);
    dimensions(m->user_meta_data, &w, &h);
    CHECK(w == 16 && h == 16);
    sample_rgb(m->user_meta_data, 8, 8, color);
    CHECK(color[0] > 100 && color[0] < 160);
    CHECK(color[1] > 100 && color[1] < 160);
    CHECK(NvBufSurfaceDestroy(nv12) == 0);

    /* Frame batch_id selects a real second surface, not a copied public header. */
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
    CHECK(NvBufSurfaceMap(surface, 1, 0, NVBUF_MAP_READ_WRITE) == 0);
    memset(surface->surfaceList[1].mappedAddr.addr[0], 90,
           surface->surfaceList[1].planeParams.pitch[0] * 24);
    CHECK(NvBufSurfaceUnMap(surface, 1, 0) == 0);
    frame->batch_id = 1;
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    m = single_meta(frame->frame_user_meta_list);
    dimensions(m->user_meta_data, &w, &h);
    CHECK(w == 32 && h == 24);
    unsigned q80 = jpeg_quant(m->user_meta_data);
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
    args.quality = 20;
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    unsigned q20 = jpeg_quant(single_meta(frame->frame_user_meta_list)->user_meta_data);
    CHECK(q20 > q80);

    /* Enqueue must snapshot the source and naming inputs before returning. */
    args.attachUsrMeta = true;
    args.saveImg = true;
    args.calcEncodeTime = true;
    args.isFrame = false;
    args.quality = 80;
    args.fileNameImg[0] = 0;
    args.objNum = 77;
    strcpy(obj->obj_label, "SNAPSHOT");
    frame->frame_num = 42;
    frame->source_id = 8;
    frame->batch_id = 0;
    FILE *timing_log = tmpfile();
    CHECK(timing_log);
    int saved_stderr = dup(fileno(stderr));
    CHECK(saved_stderr >= 0);
    CHECK(dup2(fileno(timing_log), fileno(stderr)) >= 0);
    CHECK(nvds_obj_enc_process(ctx, &args, surface, obj, frame));
    frame->frame_num = 99;
    strcpy(obj->obj_label, "REUSED");
    CHECK(NvBufSurfaceDestroy(surface) == 0);
    surface = NULL;
    CHECK(nvds_destroy_batch_meta(batch));
    batch = NULL;
    nvds_obj_enc_finish(ctx);
    fflush(stderr);
    CHECK(dup2(saved_stderr, fileno(stderr)) >= 0);
    close(saved_stderr);
    rewind(timing_log);
    char timing_text[256] = {0};
    CHECK(fgets(timing_text, sizeof(timing_text), timing_log));
    CHECK(strstr(timing_text, "JPEG encode time") != NULL);
    fclose(timing_log);
    file = fopen("42_8_77_SNAPSHOT_12x10.jpg", "rb");
    CHECK(file);
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long encoded_len = ftell(file);
    CHECK(encoded_len > 4);
    rewind(file);
    uint8_t *encoded = malloc((size_t)encoded_len);
    CHECK(encoded && fread(encoded, 1, (size_t)encoded_len, file) == (size_t)encoded_len);
    NvDsObjEncOutParams snapshot = {.outBuffer = encoded, .outLen = (uint64_t)encoded_len};
    sample_rgb(&snapshot, 2, 2, color);
    CHECK(color[0] > 180 && color[1] > 110);
    free(encoded);
    fclose(file);
    remove("42_8_77_SNAPSHOT_12x10.jpg");

    nvds_obj_enc_destroy_context(ctx);
    puts("obj_encode contract PASS");
    return 0;
}
