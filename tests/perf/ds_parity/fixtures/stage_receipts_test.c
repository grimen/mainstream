/* SPDX-License-Identifier: Apache-2.0 */
#include "../stage_receipts.h"
int main(int argc, char **argv)
{
    gst_init(NULL, NULL);
    StageReceipts receipts;
    stage_receipts_init(&receipts, 3, 2);
    GstBuffer *buffer = gst_buffer_new();
    int refs = GST_MINI_OBJECT_REFCOUNT_VALUE(buffer);
    for (unsigned stage = 0; stage < 3; stage++)
        for (unsigned source = 0; source < 3; source++)
            for (unsigned frame = 0; frame < 2; frame++)
                stage_receipts_frame(&receipts, stage, source, buffer);
    unsigned ids[3][3] = {{2, 0, 0}, {1, 0, 0}, {0, 2, 1}};
    unsigned lengths[] = {2, 1, 3};
    for (unsigned batch = 0; batch < 3; batch++) {
        NvDsFrameMeta frames[3] = {0};
        NvDsBatchMeta meta = {0};
        for (unsigned slot = 0; slot < lengths[batch]; slot++) {
            frames[slot].source_id = ids[batch][slot];
            meta.frame_meta_list = g_list_append(meta.frame_meta_list, &frames[slot]);
        }
        meta.num_frames_in_batch = lengths[batch];
        for (unsigned stage = 3; stage < 6; stage++)
            stage_receipts_batch(&receipts, stage, &meta);
        if (argc > 1 && batch == 2 && !strcmp(argv[1], "bad-count")) {
            meta.num_frames_in_batch++;
            stage_receipts_batch(&receipts, 3, &meta);
        }
        if (argc > 1 && batch == 2 && !strcmp(argv[1], "bad-source")) {
            frames[0].source_id = 3;
            stage_receipts_batch(&receipts, 3, &meta);
        }
        g_list_free(meta.frame_meta_list);
    }
    g_assert_cmpint(GST_MINI_OBJECT_REFCOUNT_VALUE(buffer), ==, refs);
    gst_buffer_unref(buffer);
    stage_receipts_emit(&receipts, stdout, TRUE, 12, 6);
    g_print("mainstream-nvinfer-primary: batch=2 calls=4 samples=6 failures=0\n");
    g_mutex_clear(&receipts.lock);
    return 0;
}
