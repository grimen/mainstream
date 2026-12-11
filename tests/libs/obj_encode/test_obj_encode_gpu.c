/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public object-encoder contract on a VA/DMABUF surface written by HIP. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <jpeglib.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"
#include <hip/hip_runtime_api.h>

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                           \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static void check_jpeg(NvDsUserMeta *meta, unsigned width, unsigned height)
{
    CHECK(meta && meta->base_meta.meta_type == NVDS_CROP_IMAGE_META);
    NvDsObjEncOutParams *out = meta->user_meta_data;
    CHECK(out && out->outBuffer && out->outLen > 4);
    CHECK(out->outBuffer[0] == 0xff && out->outBuffer[1] == 0xd8);
    CHECK(out->outBuffer[out->outLen - 2] == 0xff && out->outBuffer[out->outLen - 1] == 0xd9);
    struct jpeg_decompress_struct c = {0};
    struct jpeg_error_mgr error;
    c.err = jpeg_std_error(&error);
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, out->outBuffer, (unsigned long)out->outLen);
    CHECK(jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK);
    CHECK(c.image_width == width && c.image_height == height);
    c.out_color_space = JCS_RGB;
    CHECK(jpeg_start_decompress(&c));
    uint8_t *row = malloc((size_t)c.output_width * 3);
    CHECK(row);
    JSAMPROW ptr = row;
    CHECK(jpeg_read_scanlines(&c, &ptr, 1) == 1);
    for (unsigned x = 0; x < c.output_width; x++)
        for (unsigned ch = 0; ch < 3; ch++)
            CHECK(row[x * 3 + ch] > 95 && row[x * 3 + ch] < 165);
    free(row);
    jpeg_destroy_decompress(&c);
}

int main(void)
{
    const char *id_text = getenv("MAINSTREAM_GPU_ID");
    int gpu_id = id_text ? atoi(id_text) : 0;
    CHECK(gpu_id >= 0);
    /* A host without a usable HIP device skips (77) unless AMD is required. */
    int devices = 0;
    if (hipGetDeviceCount(&devices) != hipSuccess || gpu_id >= devices ||
        hipSetDevice(gpu_id) != hipSuccess) {
        if (getenv("MAINSTREAM_REQUIRE_AMD"))
            CHECK(false);
        printf("SKIP object JPEG HIP device %d unavailable (%d visible)\n", gpu_id, devices);
        return 77;
    }
    NvBufSurfaceCreateParams cp = {0};
    cp.width = 32;
    cp.height = 24;
    cp.gpuId = (uint32_t)gpu_id;
    cp.memType = NVBUF_MEM_CUDA_DEVICE;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    NvBufSurface *source = NULL;
    if (NvBufSurfaceCreate(&source, 1, &cp) != 0) {
        if (getenv("MAINSTREAM_REQUIRE_AMD"))
            CHECK(false);
        puts("SKIP object JPEG VA/HIP surface unavailable");
        return 77;
    }
    NvBufSurfaceMapParams exported = {0};
    CHECK(NvBufSurfaceGetMapParams(source, 0, &exported) == 0);
    CHECK(exported.memType == NVBUF_MEM_CUDA_DEVICE && exported.fd > 0);
    struct stat backing;
    CHECK(fstat((int)exported.fd, &backing) == 0);
    CHECK((uint64_t)backing.st_size >= exported.totalSize);
    CHECK(NvBufSurfaceMap(source, 0, -1, NVBUF_MAP_WRITE) == 0);
    NvBufSurfaceParams *sp = &source->surfaceList[0];
    CHECK(sp->mappedAddr.addr[0] && sp->mappedAddr.addr[1]);
    memset(sp->mappedAddr.addr[0], 0, sp->planeParams.psize[0]);
    memset(sp->mappedAddr.addr[1], 128, sp->planeParams.psize[1]);
    CHECK(NvBufSurfaceSyncForDevice(source, 0, -1) == 0);
    CHECK(NvBufSurfaceUnMap(source, 0, -1) == 0);
    CHECK(NvBufSurfaceMapCudaBuffer(source, 0) == 0);
    void *hip_pixels = source->surfaceList[0].mappedAddr.cudaPtr;
    CHECK(hip_pixels != NULL);
    CHECK(hipMemsetAsync(hip_pixels, 128, exported.planes[0].psize, NULL) == hipSuccess);

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    CHECK(batch);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    CHECK(frame);
    frame->batch_id = 0;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    CHECK(obj);
    obj->rect_params.left = 4;
    obj->rect_params.top = 4;
    obj->rect_params.width = 16;
    obj->rect_params.height = 16;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsObjEncCtxHandle ctx = nvds_obj_enc_create_context(gpu_id);
    CHECK(ctx);
    NvDsObjEncUsrArgs args = {0};
    args.attachUsrMeta = true;
    args.isFrame = true;
    args.quality = 80;
    CHECK(nvds_obj_enc_process(ctx, &args, source, NULL, frame));
    args.isFrame = false;
    CHECK(nvds_obj_enc_process(ctx, &args, source, obj, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(NvBufSurfaceUnMapCudaBuffer(source, 0) == 0);
    CHECK(frame->frame_user_meta_list && !frame->frame_user_meta_list->next);
    CHECK(obj->obj_user_meta_list && !obj->obj_user_meta_list->next);
    check_jpeg(frame->frame_user_meta_list->data, 32, 24);
    check_jpeg(obj->obj_user_meta_list->data, 16, 16);

    NvBufSurface *imported = NULL;
    CHECK(NvBufSurfaceImport(&imported, &exported) == 0);
    CHECK(imported && imported->isImportedBuf);
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
    args.isFrame = true;
    CHECK(nvds_obj_enc_process(ctx, &args, imported, NULL, frame));
    CHECK(NvBufSurfaceDestroy(source) == 0);
    CHECK(NvBufSurfaceDestroy(imported) == 0);
    nvds_obj_enc_finish(ctx);
    check_jpeg(frame->frame_user_meta_list->data, 32, 24);
    nvds_obj_enc_destroy_context(ctx);
    CHECK(nvds_destroy_batch_meta(batch));
    puts("object JPEG VA/DMABUF/HIP PASS");
    return 0;
}
