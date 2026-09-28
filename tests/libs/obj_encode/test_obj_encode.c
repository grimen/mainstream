/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public nvds_obj_encode.h contract tests: output JPEG, crop, scale, metadata. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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

int main(void)
{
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
