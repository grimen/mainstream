/* SPDX-License-Identifier: Apache-2.0 */
/* Compile MAINSTREAM_TRACKER_SOURCE from an explicitly recorded open-source
 * worktree. This translation unit observes its private wrapper without editing
 * the runtime or adding exported runtime interfaces. */
#include "tracker_phase_observer.h"
#include MAINSTREAM_TRACKER_SOURCE
#include <cstdio>

static TrackerPhaseObservation *active;
static NvMOTStatus observe_process(NvMOTContextHandle ctx, NvMOTProcessParams *params,
                                   NvMOTTrackedObjBatch *output)
{
    return active->invoke(ctx, params, output);
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    char *end = nullptr;
    unsigned long count = strtoul(argv[1], &end, 10);
    if (!count || count > 10000 || *end)
        return 2;
    bool observed = strcmp(argv[2], "observed") == 0;
    if (!observed && strcmp(argv[2], "plain") != 0)
        return 2;
    gst_init(nullptr, nullptr);
    auto *self =
        GST_NVTRACKER(g_object_new(gst_nv_tracker_get_type(), "tracker-width", 960,
                                   "tracker-height", 544, "display-tracking-id", FALSE, nullptr));
    if (!gst_nv_tracker_start(GST_BASE_TRANSFORM(self)) || self->dummy || !self->ctx)
        return 1;
    auto process = self->api.Process;
    uint32_t capacity = self->max_targets;
    if (observed)
        self->api.Process = observe_process;
    uint64_t prep = 0, backend = 0, tail = 0, overhead = 0, masks = 0, slots = 0, total = 0;
    uint64_t objects = 0;
    bool valid = true;
    for (unsigned long iteration = 0; iteration < count + 1; ++iteration) {
        auto *batch = nvds_create_batch_meta(1);
        auto *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_frame_width = frame->pipeline_width = 960;
        frame->source_frame_height = frame->pipeline_height = 544;
        frame->bInferDone = TRUE;
        frame->frame_num = iteration;
        nvds_add_frame_meta_to_batch(batch, frame);
        for (unsigned i = 0; i < 20; ++i) {
            auto *object = nvds_acquire_obj_meta_from_pool(batch);
            object->class_id = 0;
            object->confidence = 0.9f;
            object->object_id = UNTRACKED_OBJECT_ID;
            object->rect_params.left = 10 + (i % 5) * 100;
            object->rect_params.top = 10 + (i / 5) * 100;
            object->rect_params.width = object->rect_params.height = 40;
            nvds_add_obj_meta_to_frame(frame, object, nullptr);
        }
        std::vector<NvDsFrameMeta *> frames{frame};
        std::vector<guint> sequence{0};
        TrackerPhaseObservation observation(process);
        active = &observation;
        auto start = TrackerPhaseObservation::monotonic_ns();
        if (observed)
            observation.begin();
        process_group(self, frames, sequence, self->ctx, self->max_targets, nullptr);
        if (observed)
            observation.finish();
        uint64_t elapsed = TrackerPhaseObservation::monotonic_ns() - start;
        if (iteration) {
            total += observed ? observation.total_ns : elapsed;
            prep += observation.preparation_ns;
            backend += observation.process_ns;
            tail += observation.attachment_cleanup_ns;
            overhead += observation.observer_ns;
            masks += observation.mask_capacity_bytes;
            slots += observation.mask_slots;
            valid = valid && (!observed || (observation.valid && !observation.failures));
            for (auto *item = frame->obj_meta_list; item; item = item->next) {
                auto *object = static_cast<NvDsObjectMeta *>(item->data);
                valid = valid && object->object_id != UNTRACKED_OBJECT_ID &&
                        object->tracker_bbox_info.org_bbox_coords.width == 40;
                ++objects;
            }
        }
        nvds_destroy_batch_meta(batch);
        if (!valid)
            break;
    }
    self->api.Process = process;
    valid = gst_nv_tracker_stop(GST_BASE_TRANSFORM(self)) && valid;
    gst_object_unref(self);
    valid = valid && objects == count * 20;
    std::printf("TRACKER_PROFILE {\"status\":\"%s\",\"observed\":%s,\"frames\":%lu,"
                "\"detections\":%lu,\"targets_capacity\":%u,\"width\":960,\"height\":544,"
                "\"warmup_frames\":1,\"preparation_ns\":%lu,\"process_ns\":%lu,"
                "\"attachment_cleanup_ns\":%lu,\"observer_ns\":%lu,\"total_ns\":%lu,"
                "\"mask_slots\":%lu,\"mask_capacity_bytes\":%lu}\n",
                valid ? "complete" : "failed", observed ? "true" : "false", count, objects,
                capacity, prep, backend, tail, overhead, total, slots, masks);
    return valid ? 0 : 1;
}
