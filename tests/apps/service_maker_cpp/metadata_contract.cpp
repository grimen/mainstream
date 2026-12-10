// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for the Service Maker metadata wrappers (metadata.hpp).
// The batch is built with the public nvdsmeta.h pool API, as an upstream
// element would, and then read and extended through the wrappers only.
#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include "metadata.hpp"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvdspreprocess_meta.h"

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

// Runs one contract section; an escaping exception fails that section only.
template <typename F> void section(const char *name, F &&fn)
{
    try {
        fn();
    }
    catch (const std::exception &error) {
        std::fprintf(stderr, "%s: unexpected exception: %s\n", name, error.what());
        ++failures;
    }
}

using namespace deepstream;

constexpr unsigned int kFrames = 3;
constexpr unsigned int kObjectsPerFrame = 4;

NvDsBatchMeta *make_batch()
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(kFrames);
    for (unsigned int f = 0; f < kFrames; ++f) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->pad_index = 10 + f;
        frame->batch_id = f;
        frame->frame_num = 100 + static_cast<int>(f);
        frame->source_id = 20 + f;
        frame->source_frame_width = 1920;
        frame->source_frame_height = 1080;
        frame->pipeline_width = 1280;
        frame->pipeline_height = 720;
        frame->buf_pts = 1000 * (f + 1);
        frame->ntp_timestamp = 5000 + f;
        nvds_add_frame_meta_to_batch(batch, frame);
        for (unsigned int o = 0; o < kObjectsPerFrame; ++o) {
            NvDsObjectMeta *object = nvds_acquire_obj_meta_from_pool(batch);
            object->class_id = o;
            object->object_id = f * 100 + o;
            nvds_add_obj_meta_to_frame(frame, object, nullptr);
        }
    }
    return batch;
}

void frames_and_objects_are_visited_once(NvDsBatchMeta *raw)
{
    BatchMetadata batch(raw);
    CHECK(static_cast<bool>(batch));
    CHECK(batch.nFrames() == kFrames);
    CHECK(!batch.isAudioBatch());

    std::set<unsigned int> sources;
    std::set<unsigned long> objects;
    unsigned int object_visits = 0;
    const unsigned int frames = batch.iterate([&](const FrameMetadata &frame) {
        sources.insert(frame.sourceId());
        CHECK(frame.padIndex() == frame.sourceId() - 10);
        CHECK(frame.frameNum() == static_cast<int>(100 + frame.batchId()));
        CHECK(frame.sourceWidth() == 1920 && frame.sourceHeight() == 1080);
        CHECK(frame.pipelineWidth() == 1280 && frame.pipelineHeight() == 720);
        CHECK(frame.bufferPTS() == 1000 * (frame.batchId() + 1));
        CHECK(frame.ntpTimestamp() == 5000 + frame.batchId());
        const unsigned int count = frame.iterate([&](const ObjectMetadata &object) {
            objects.insert(object.objectId());
            ++object_visits;
        });
        CHECK(count == kObjectsPerFrame);
    });
    CHECK(frames == kFrames);
    CHECK(sources.size() == kFrames);
    CHECK(object_visits == kFrames * kObjectsPerFrame);
    CHECK(objects.size() == kFrames * kObjectsPerFrame);

    // The iterator form visits the same frames and objects, each exactly once.
    FrameMetadata::Iterator frame_it;
    batch.initiateIterator(frame_it);
    std::set<unsigned int> iterated_sources;
    unsigned int iterated_objects = 0;
    for (; !frame_it->done(); frame_it->next()) {
        iterated_sources.insert((*frame_it)->sourceId());
        ObjectMetadata::Iterator object_it;
        frame_it->get().initiateIterator(object_it);
        for (; !object_it->done(); object_it->next())
            ++iterated_objects;
    }
    CHECK(iterated_sources == sources);
    CHECK(iterated_objects == kFrames * kObjectsPerFrame);

    // Two iterators at the start compare equal; advancing one separates them.
    FrameMetadata::Iterator a, b;
    batch.initiateIterator(a);
    batch.initiateIterator(b);
    CHECK(*a == *b);
    a->next();
    CHECK(*a != *b);
    b->next();
    CHECK(*a == *b);
}

void object_properties_round_trip(NvDsBatchMeta *raw)
{
    NvDsObjectMeta *raw_object = nvds_acquire_obj_meta_from_pool(raw);
    ObjectMetadata object(raw_object);
    object.setUniqueComponentId(7);
    object.setClassId(3);
    object.setObjectId(123456789UL);
    object.setConfidence(0.75f);
    object.setTrackerConfidence(0.5f);
    NvOSD_RectParams rect{};
    rect.left = 1;
    rect.top = 2;
    rect.width = 30;
    rect.height = 40;
    object.setRectParams(rect);
    NvOSD_MaskParams mask{};
    mask.width = 8;
    mask.height = 9;
    object.setMaskParams(mask);
    NvOSD_TextParams text{};
    text.x_offset = 11;
    text.y_offset = 12;
    object.setTextParams(text);
    NvBbox_Coords coords{};
    coords.left = 5;
    coords.width = 6;
    object.setNvBboxInfo(coords);
    object.setLabel("person");

    CHECK(object.uniqueComponentId() == 7);
    CHECK(object.classId() == 3);
    CHECK(object.objectId() == 123456789UL);
    CHECK(object.confidence() == 0.75f);
    CHECK(object.trackerConfidence() == 0.5f);
    CHECK(object.rectParams().left == 1 && object.rectParams().top == 2);
    CHECK(object.rectParams().width == 30 && object.rectParams().height == 40);
    CHECK(object.maskParams().width == 8 && object.maskParams().height == 9);
    CHECK(object.textParams().x_offset == 11 && object.textParams().y_offset == 12);
    CHECK(object.nvBboxInfo().left == 5 && object.nvBboxInfo().width == 6);
    CHECK(object.label() == "person");

    // The label is a fixed-size field; an over-long label is truncated, not overrun.
    object.setLabel(std::string(MAX_LABEL_SIZE * 2, 'x'));
    CHECK(object.label() == std::string(MAX_LABEL_SIZE - 1, 'x'));

    // Mutable accessors return references into the metadata.
    object.rectParams().left = 99;
    CHECK(ObjectMetadata(raw_object).rectParams().left == 99);
    nvds_add_obj_meta_to_frame(nvds_get_nth_frame_meta(raw->frame_meta_list, 0), raw_object,
                               nullptr);
}

void empty_metadata_is_void()
{
    ObjectMetadata object;
    FrameMetadata frame;
    BatchMetadata batch;
    UserMetadata user(nullptr);
    ClassifierMetadata classifier;
    RoiMetadata roi;
    DisplayMetadata display;
    PreprocessBatchUserMetadata preprocess;
    CHECK(!object && !frame && !batch && !user && !classifier && !roi && !display && !preprocess);

    // Setters on an empty object are harmless; getters report defaults.
    object.setClassId(5);
    object.setUniqueComponentId(5);
    object.setObjectId(5);
    object.setConfidence(1);
    object.setTrackerConfidence(1);
    object.setLabel("x");
    CHECK(object.classId() == 0 && object.uniqueComponentId() == 0 && object.objectId() == 0);
    CHECK(object.confidence() == 0 && object.trackerConfidence() == 0 && object.label().empty());

    CHECK(frame.iterate([](const ObjectMetadata &) {}) == 0);
    CHECK(frame.padIndex() == 0 && frame.batchId() == 0 && frame.frameNum() == 0);
    CHECK(frame.sourceId() == 0 && frame.sourceWidth() == 0 && frame.sourceHeight() == 0);
    CHECK(frame.pipelineWidth() == 0 && frame.pipelineHeight() == 0);
    CHECK(frame.bufferPTS() == 0 && frame.ntpTimestamp() == 0);
    ObjectMetadata::Iterator objects;
    frame.initiateIterator(objects);
    CHECK(objects->done() && !objects->get());

    CHECK(batch.iterate([](const FrameMetadata &) {}) == 0);
    CHECK(batch.iterate([](const UserMetadata &) {}, NVDS_EVENT_MSG_META) == 0);
    CHECK(batch.nFrames() == 0);
    FrameMetadata::Iterator frames;
    batch.initiateIterator(frames);
    CHECK(frames->done());
    EventMessageUserMetadata event;
    DisplayMetadata acquired;
    CHECK(!batch.acquire(event));
    CHECK(!batch.acquire(acquired));

    user.setMetaType(NVDS_EVENT_MSG_META);
    user.setUserData(&user, nullptr, nullptr);
    CHECK(user.metaType() == 0 && user.userData() == nullptr);
    event.generate(object, frame);
    CHECK(!event);

    CHECK(classifier.nLabels() == 0 && classifier.getLabel(0).empty());
    CHECK(roi.iterate([](const ClassifierMetadata &) {}) == 0);
    CHECK(!roi.frameMetadata());
    NvOSD_TextParams text{};
    CHECK(!display.add(text));
    CHECK(preprocess.getRois().empty());

    // Appending void metadata to a frame changes nothing.
    NvDsFrameMeta raw_frame{};
    FrameMetadata real_frame(&raw_frame);
    real_frame.append(display);
    real_frame.append(user);
    CHECK(raw_frame.display_meta_list == nullptr && raw_frame.frame_user_meta_list == nullptr);
}

void display_metadata_is_attached_to_frame(NvDsBatchMeta *raw)
{
    BatchMetadata batch(raw);
    DisplayMetadata display;
    CHECK(batch.acquire(display));
    CHECK(static_cast<bool>(display));

    // The sample builds text on the stack: the metadata must keep its own copy.
    char text[] = "Person = 4";
    NvOSD_TextParams params{};
    params.display_text = text;
    params.x_offset = 10;
    params.font_params.font_size = 12;
    CHECK(display.add(params));
    std::memset(text, 0, sizeof(text));

    NvOSD_TextParams unnamed{};
    unnamed.display_text = nullptr;
    for (unsigned int i = 1; i < MAX_ELEMENTS_IN_DISPLAY_META; ++i)
        CHECK(display.add(unnamed));
    CHECK(!display.add(unnamed));  // capacity is MAX_ELEMENTS_IN_DISPLAY_META labels

    NvDsFrameMeta *raw_frame = nvds_get_nth_frame_meta(raw->frame_meta_list, 0);
    FrameMetadata frame(raw_frame);
    frame.append(display);
    CHECK(g_list_length(raw_frame->display_meta_list) == 1);
    auto *attached = static_cast<NvDsDisplayMeta *>(raw_frame->display_meta_list->data);
    CHECK(attached->num_labels == MAX_ELEMENTS_IN_DISPLAY_META);
    CHECK(attached->text_params[0].display_text &&
          std::strcmp(attached->text_params[0].display_text, "Person = 4") == 0);
    CHECK(attached->text_params[0].x_offset == 10);
    CHECK(attached->text_params[0].font_params.font_size == 12);
    // A label without a font still renders with a usable font name.
    CHECK(attached->text_params[1].font_params.font_name != nullptr);
}

void event_message_metadata(NvDsBatchMeta *raw)
{
    BatchMetadata batch(raw);
    NvDsFrameMeta *raw_frame = nvds_get_nth_frame_meta(raw->frame_meta_list, 1);
    FrameMetadata frame(raw_frame);
    NvDsObjectMeta *raw_object = nvds_acquire_obj_meta_from_pool(raw);
    raw_object->class_id = 1;
    raw_object->object_id = 42;
    raw_object->confidence = 0.9f;
    raw_object->rect_params.left = 1;
    raw_object->rect_params.top = 2;
    raw_object->rect_params.width = 3;
    raw_object->rect_params.height = 4;
    ObjectMetadata object(raw_object);

    EventMessageUserMetadata event;
    CHECK(batch.acquire(event));
    event.generate(object, frame, "sensor-7", "file:///clip.mp4", {"car", "bicycle"});
    CHECK(event.metaType() == NVDS_EVENT_MSG_META);
    auto *msg = static_cast<NvDsEventMsgMeta *>(event.userData());
    CHECK(msg != nullptr);
    if (msg) {
        CHECK(msg->objType == NVDS_OBJECT_TYPE_BICYCLE);
        CHECK(msg->objClassId == 1);
        CHECK(msg->sensorId == static_cast<gint>(frame.sourceId()));
        CHECK(msg->frameId == frame.frameNum());
        CHECK(msg->confidence == 0.9f);
        CHECK(msg->trackingId == 42);
        CHECK(msg->bbox.left == 1 && msg->bbox.top == 2);
        CHECK(msg->bbox.width == 3 && msg->bbox.height == 4);
        CHECK(msg->objectId && std::string(msg->objectId) == "42");
        CHECK(msg->sensorStr && std::string(msg->sensorStr) == "sensor-7");
        CHECK(msg->videoPath && std::string(msg->videoPath) == "file:///clip.mp4");
        CHECK(msg->ts && std::strlen(msg->ts) >= 20);  // ISO 8601 UTC timestamp
    }

    frame.append(static_cast<const UserMetadata &>(event));
    CHECK(g_list_length(raw_frame->frame_user_meta_list) == 1);

    // nvmsgconv copies event metadata between buffers: the copy must be deep.
    auto *user = static_cast<NvDsUserMeta *>(raw_frame->frame_user_meta_list->data);
    auto *copy = static_cast<NvDsEventMsgMeta *>(
        user->base_meta.copy_func(user, user->base_meta.batch_meta));
    CHECK(copy && copy != msg);
    if (copy && msg) {
        CHECK(copy->sensorStr != msg->sensorStr && std::string(copy->sensorStr) == "sensor-7");
        CHECK(copy->objectId != msg->objectId && std::string(copy->objectId) == "42");
        CHECK(copy->trackingId == 42);
        NvDsUserMeta holder{};
        holder.user_meta_data = copy;
        user->base_meta.release_func(&holder, nullptr);
    }

    // Labels decide the object type; class ids without labels use the
    // TrafficCamNet order (car, bicycle, person, road sign).
    struct Case {
        unsigned int class_id;
        std::vector<std::string> labels;
        NvDsObjectType expected;
    };
    const std::vector<Case> cases = {
        {0, {"Vehicle"}, NVDS_OBJECT_TYPE_VEHICLE},
        {0, {"car"}, NVDS_OBJECT_TYPE_VEHICLE},
        {0, {"truck"}, NVDS_OBJECT_TYPE_VEHICLE},
        {0, {"bus"}, NVDS_OBJECT_TYPE_VEHICLE},
        {0, {"pedestrian"}, NVDS_OBJECT_TYPE_PERSON},
        {0, {"bike"}, NVDS_OBJECT_TYPE_BICYCLE},
        {0, {"bicyclist"}, NVDS_OBJECT_TYPE_BICYCLE},
        {0, {"roadsign"}, NVDS_OBJECT_TYPE_ROADSIGN},
        {0, {"Traffic Sign"}, NVDS_OBJECT_TYPE_ROADSIGN},
        {0, {"face"}, NVDS_OBJECT_TYPE_FACE},
        {0, {"bag"}, NVDS_OBJECT_TYPE_BAG},
        {0, {"product"}, NVDS_OBJECT_TYPE_PRODUCT},
        {0, {"tree"}, NVDS_OBJECT_TYPE_CUSTOM},
        {0, {}, NVDS_OBJECT_TYPE_VEHICLE},
        {1, {}, NVDS_OBJECT_TYPE_BICYCLE},
        {2, {}, NVDS_OBJECT_TYPE_PERSON},
        {3, {}, NVDS_OBJECT_TYPE_ROADSIGN},
        {4, {}, NVDS_OBJECT_TYPE_CUSTOM},
        {5, {"car"}, NVDS_OBJECT_TYPE_CUSTOM},
    };
    for (const auto &c : cases) {
        NvDsObjectMeta probe_object{};
        probe_object.class_id = c.class_id;
        NvDsUserMeta probe_user{};
        EventMessageUserMetadata probe_event(&probe_user);
        probe_event.generate(ObjectMetadata(&probe_object), frame, "s", "u", c.labels);
        auto *generated = static_cast<NvDsEventMsgMeta *>(probe_user.user_meta_data);
        CHECK(generated && generated->objType == c.expected);
        if (!generated || generated->objType != c.expected)
            std::fprintf(stderr, "  class %u, %zu labels\n", c.class_id, c.labels.size());
        probe_user.base_meta.release_func(&probe_user, nullptr);
    }
    nvds_add_obj_meta_to_frame(raw_frame, raw_object, nullptr);
}

void batch_user_metadata_is_filtered_by_type(NvDsBatchMeta *raw)
{
    BatchMetadata batch(raw);
    const int custom_type =
        static_cast<int>(nvds_get_user_meta_type(const_cast<gchar *>("MAINSTREAM.TEST.CUSTOM")));
    static int payload_a = 1, payload_b = 2, payload_c = 3;
    for (int *payload : {&payload_a, &payload_b}) {
        NvDsUserMeta *meta = nvds_acquire_user_meta_from_pool(raw);
        UserMetadata user(meta);
        user.setMetaType(custom_type);
        user.setUserData(payload, nullptr, nullptr);
        nvds_add_user_meta_to_batch(raw, meta);
    }
    NvDsUserMeta *other = nvds_acquire_user_meta_from_pool(raw);
    UserMetadata(other).setMetaType(custom_type + 1);
    UserMetadata(other).setUserData(&payload_c, nullptr, nullptr);
    nvds_add_user_meta_to_batch(raw, other);

    std::set<int> seen;
    const unsigned int count = batch.iterate(
        [&](const UserMetadata &user) {
            CHECK(user.metaType() == custom_type);
            seen.insert(*static_cast<int *>(user.userData()));
        },
        custom_type);
    CHECK(count == 2);
    CHECK(seen == std::set<int>({1, 2}));
    CHECK(batch.iterate([](const UserMetadata &) {}, custom_type + 2) == 0);
}

void classifier_and_roi_metadata(NvDsBatchMeta *raw)
{
    NvDsClassifierMeta *raw_classifier = nvds_acquire_classifier_meta_from_pool(raw);
    const char *names[] = {"red", nullptr, "blue"};
    for (const char *name : names) {
        NvDsLabelInfo *label = nvds_acquire_label_info_meta_from_pool(raw);
        if (name)
            g_strlcpy(label->result_label, name, MAX_LABEL_SIZE);
        nvds_add_label_info_meta_to_classifier(raw_classifier, label);
    }
    // A label longer than the fixed field is carried in pResult_label.
    auto *long_label =
        static_cast<NvDsLabelInfo *>(g_list_nth_data(raw_classifier->label_info_list, 1));
    const std::string long_text(MAX_LABEL_SIZE + 10, 'z');
    long_label->pResult_label = g_strdup(long_text.c_str());

    ClassifierMetadata classifier(raw_classifier);
    CHECK(classifier.nLabels() == 3);
    CHECK(classifier.getLabel(0) == "red");
    CHECK(classifier.getLabel(1) == long_text);
    CHECK(classifier.getLabel(2) == "blue");
    CHECK(classifier.getLabel(3).empty());

    NvDsFrameMeta *raw_frame = nvds_get_nth_frame_meta(raw->frame_meta_list, 0);
    NvDsRoiMeta roi_meta{};
    roi_meta.roi.left = 4;
    roi_meta.roi.width = 64;
    roi_meta.frame_meta = raw_frame;
    nvds_add_classifier_meta_to_roi(&roi_meta, raw_classifier);
    RoiMetadata roi(&roi_meta);
    CHECK(roi.rectParams().left == 4 && roi.rectParams().width == 64);
    CHECK(roi.frameMetadata().sourceId() == FrameMetadata(raw_frame).sourceId());
    unsigned int labels = 0;
    CHECK(roi.iterate([&](const ClassifierMetadata &c) { labels += c.nLabels(); }) == 1);
    CHECK(labels == 3);

    // Preprocess batch metadata exposes its ROIs; other user meta types do not convert.
    auto *preprocess = new GstNvDsPreProcessBatchMeta{};
    preprocess->roi_vector.push_back(roi_meta);
    preprocess->roi_vector.push_back(roi_meta);
    preprocess->roi_vector[1].roi.left = 8;
    NvDsUserMeta user{};
    user.base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
    user.user_meta_data = preprocess;
    PreprocessBatchUserMetadata converted{UserMetadata(&user)};
    CHECK(static_cast<bool>(converted));
    const auto rois = converted.getRois();
    CHECK(rois.size() == 2);
    if (rois.size() == 2)
        CHECK(rois[0].rectParams().left == 4 && rois[1].rectParams().left == 8);
    user.base_meta.meta_type = NVDS_EVENT_MSG_META;
    PreprocessBatchUserMetadata wrong_type{UserMetadata(&user)};
    CHECK(!wrong_type);
    CHECK(wrong_type.getRois().empty());
    delete preprocess;
    roi_meta.classifier_meta_list = g_list_remove(roi_meta.classifier_meta_list, raw_classifier);
    g_list_free(roi_meta.classifier_meta_list);
}
}  // namespace

int main()
{
    NvDsBatchMeta *batch = make_batch();
    section("frames_and_objects_are_visited_once",
            [&] { frames_and_objects_are_visited_once(batch); });
    section("object_properties_round_trip", [&] { object_properties_round_trip(batch); });
    section("empty_metadata_is_void", [&] { empty_metadata_is_void(); });
    section("display_metadata_is_attached_to_frame",
            [&] { display_metadata_is_attached_to_frame(batch); });
    section("event_message_metadata", [&] { event_message_metadata(batch); });
    section("batch_user_metadata_is_filtered_by_type",
            [&] { batch_user_metadata_is_filtered_by_type(batch); });
    section("classifier_and_roi_metadata", [&] { classifier_and_roi_metadata(batch); });
    nvds_destroy_batch_meta(batch);
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
