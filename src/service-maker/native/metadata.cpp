// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <algorithm>
#include <cctype>
#include <cstring>
#include "metadata.hpp"
#include "nvds_roi_meta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvdspreprocess_meta.h"

namespace deepstream {
namespace {
NvDsObjectType event_object_type(unsigned int class_id, const std::vector<std::string> &labels)
{
    if (class_id < labels.size()) {
        std::string label = labels[class_id];
        const auto not_space = [](unsigned char c) { return !std::isspace(c); };
        label.erase(label.begin(), std::find_if(label.begin(), label.end(), not_space));
        label.erase(std::find_if(label.rbegin(), label.rend(), not_space).base(), label.end());
        std::transform(label.begin(), label.end(), label.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (label == "vehicle" || label == "car" || label == "truck" || label == "bus")
            return NVDS_OBJECT_TYPE_VEHICLE;
        if (label == "person" || label == "pedestrian")
            return NVDS_OBJECT_TYPE_PERSON;
        if (label == "bicycle" || label == "bike" || label == "bicyclist")
            return NVDS_OBJECT_TYPE_BICYCLE;
        if (label == "road sign" || label == "roadsign" || label == "traffic sign")
            return NVDS_OBJECT_TYPE_ROADSIGN;
        if (label == "face")
            return NVDS_OBJECT_TYPE_FACE;
        if (label == "bag")
            return NVDS_OBJECT_TYPE_BAG;
        if (label == "product")
            return NVDS_OBJECT_TYPE_PRODUCT;
        return NVDS_OBJECT_TYPE_CUSTOM;
    }
    // The bundled detector's class order is vehicle, bicycle, person, road sign.
    if (labels.empty()) {
        switch (class_id) {
            case 0:
                return NVDS_OBJECT_TYPE_VEHICLE;
            case 1:
                return NVDS_OBJECT_TYPE_BICYCLE;
            case 2:
                return NVDS_OBJECT_TYPE_PERSON;
            case 3:
                return NVDS_OBJECT_TYPE_ROADSIGN;
            default:
                break;
        }
    }
    return NVDS_OBJECT_TYPE_CUSTOM;
}
void release_event(gpointer raw, gpointer)
{
    auto *event = static_cast<NvDsEventMsgMeta *>(static_cast<NvDsUserMeta *>(raw)->user_meta_data);
    if (!event)
        return;
    g_free(event->ts);
    g_free(event->objectId);
    g_free(event->sensorStr);
    g_free(event->videoPath);
    g_free(event);
}
gpointer copy_event(gpointer raw, gpointer)
{
    const auto *source =
        static_cast<NvDsEventMsgMeta *>(static_cast<NvDsUserMeta *>(raw)->user_meta_data);
    if (!source)
        return nullptr;
    auto *copy = g_new0(NvDsEventMsgMeta, 1);
    *copy = *source;
    copy->ts = g_strdup(source->ts);
    copy->objectId = g_strdup(source->objectId);
    copy->sensorStr = g_strdup(source->sensorStr);
    copy->videoPath = g_strdup(source->videoPath);
    return copy;
}
template <class T> class ListIterator final : public AbstractIterator<T> {
  public:
    explicit ListIterator(GList *list)
        : AbstractIterator<T>(T(list ? list->data : nullptr)), current_(list)
    {
    }
    AbstractIterator<T> &next() override
    {
        current_ = current_ ? current_->next : nullptr;
        this->data_ = T(current_ ? current_->data : nullptr);
        return *this;
    }
    bool done() override
    {
        return current_ == nullptr;
    }

  protected:
    bool equals(const AbstractIterator<T> &other) const override
    {
        const auto *rhs = dynamic_cast<const ListIterator<T> *>(&other);
        return rhs && current_ == rhs->current_;
    }

  private:
    GList *current_;
};
}  // namespace

Metadata::Metadata(void *data) : data_(data)
{
}
Metadata::~Metadata() = default;
ObjectMetadata::ObjectMetadata(void *data) : Metadata(data)
{
}
ObjectMetadata::~ObjectMetadata() = default;
unsigned int ObjectMetadata::uniqueComponentId() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->unique_component_id : 0;
}
void ObjectMetadata::setUniqueComponentId(unsigned int id)
{
    if (data_)
        static_cast<NvDsObjectMeta *>(data_)->unique_component_id = id;
}
unsigned int ObjectMetadata::classId() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->class_id : 0;
}
void ObjectMetadata::setClassId(unsigned int id)
{
    if (data_)
        static_cast<NvDsObjectMeta *>(data_)->class_id = id;
}
unsigned long ObjectMetadata::objectId() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->object_id : 0;
}
void ObjectMetadata::setObjectId(unsigned long id)
{
    if (data_)
        static_cast<NvDsObjectMeta *>(data_)->object_id = id;
}
float ObjectMetadata::confidence() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->confidence : 0;
}
void ObjectMetadata::setConfidence(float confidence)
{
    if (data_)
        static_cast<NvDsObjectMeta *>(data_)->confidence = confidence;
}
float ObjectMetadata::trackerConfidence() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->tracker_confidence : 0;
}
void ObjectMetadata::setTrackerConfidence(float confidence)
{
    if (data_)
        static_cast<NvDsObjectMeta *>(data_)->tracker_confidence = confidence;
}
NvOSD_RectParams &ObjectMetadata::rectParams() const
{
    return static_cast<NvDsObjectMeta *>(data_)->rect_params;
}
void ObjectMetadata::setRectParams(const NvOSD_RectParams &value)
{
    rectParams() = value;
}
NvOSD_MaskParams &ObjectMetadata::maskParams() const
{
    return static_cast<NvDsObjectMeta *>(data_)->mask_params;
}
void ObjectMetadata::setMaskParams(const NvOSD_MaskParams &value)
{
    maskParams() = value;
}
NvOSD_TextParams &ObjectMetadata::textParams() const
{
    return static_cast<NvDsObjectMeta *>(data_)->text_params;
}
void ObjectMetadata::setTextParams(const NvOSD_TextParams &value)
{
    textParams() = value;
}
std::string ObjectMetadata::label() const
{
    return data_ ? static_cast<NvDsObjectMeta *>(data_)->obj_label : "";
}
void ObjectMetadata::setLabel(std::string value)
{
    if (data_)
        g_strlcpy(static_cast<NvDsObjectMeta *>(data_)->obj_label, value.c_str(), MAX_LABEL_SIZE);
}
// The tracker's box: kitti_dump_probe writes nvBboxInfo() with
// trackerConfidence() for its tracker output, as deepstream-app's
// write_kitti_track_output writes tracker_bbox_info with tracker_confidence.
NvBbox_Coords &ObjectMetadata::nvBboxInfo() const
{
    return static_cast<NvDsObjectMeta *>(data_)->tracker_bbox_info.org_bbox_coords;
}
void ObjectMetadata::setNvBboxInfo(const NvBbox_Coords &value)
{
    nvBboxInfo() = value;
}

FrameMetadata::FrameMetadata(void *data) : Metadata(data)
{
}
FrameMetadata::~FrameMetadata() = default;
unsigned int FrameMetadata::iterate(const std::function<void(const ObjectMetadata &)> &fn) const
{
    unsigned int count = 0;
    if (data_)
        for (GList *item = static_cast<NvDsFrameMeta *>(data_)->obj_meta_list; item;
             item = item->next) {
            fn(ObjectMetadata(item->data));
            ++count;
        }
    return count;
}
void FrameMetadata::initiateIterator(ObjectMetadata::Iterator &iterator) const
{
    iterator = std::make_unique<ListIterator<ObjectMetadata>>(
        data_ ? static_cast<NvDsFrameMeta *>(data_)->obj_meta_list : nullptr);
}
unsigned int FrameMetadata::padIndex() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->pad_index : 0;
}
unsigned int FrameMetadata::batchId() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->batch_id : 0;
}
int FrameMetadata::frameNum() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->frame_num : 0;
}
unsigned int FrameMetadata::sourceId() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->source_id : 0;
}
unsigned int FrameMetadata::sourceWidth() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->source_frame_width : 0;
}
unsigned int FrameMetadata::sourceHeight() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->source_frame_height : 0;
}
unsigned int FrameMetadata::pipelineWidth() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->pipeline_width : 0;
}
unsigned int FrameMetadata::pipelineHeight() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->pipeline_height : 0;
}
uint64_t FrameMetadata::bufferPTS() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->buf_pts : 0;
}
uint64_t FrameMetadata::ntpTimestamp() const
{
    return data_ ? static_cast<NvDsFrameMeta *>(data_)->ntp_timestamp : 0;
}
void FrameMetadata::append(const UserMetadata &value)
{
    if (data_ && value.data_)
        nvds_add_user_meta_to_frame(static_cast<NvDsFrameMeta *>(data_),
                                    static_cast<NvDsUserMeta *>(value.data_));
}

BatchMetadata::BatchMetadata(void *data) : Metadata(data)
{
}
BatchMetadata::~BatchMetadata() = default;
unsigned int BatchMetadata::iterate(const std::function<void(const FrameMetadata &)> &fn) const
{
    unsigned int count = 0;
    if (data_)
        for (GList *item = static_cast<NvDsBatchMeta *>(data_)->frame_meta_list; item;
             item = item->next) {
            fn(FrameMetadata(item->data));
            ++count;
        }
    return count;
}
void BatchMetadata::initiateIterator(FrameMetadata::Iterator &iterator) const
{
    iterator = std::make_unique<ListIterator<FrameMetadata>>(
        data_ ? static_cast<NvDsBatchMeta *>(data_)->frame_meta_list : nullptr);
}
unsigned int BatchMetadata::nFrames() const
{
    return data_ ? static_cast<NvDsBatchMeta *>(data_)->num_frames_in_batch : 0;
}
bool BatchMetadata::isAudioBatch() const
{
    return false;
}
bool BatchMetadata::acquire(EventMessageUserMetadata &value)
{
    if (!data_)
        return false;
    value.data_ = nvds_acquire_user_meta_from_pool(static_cast<NvDsBatchMeta *>(data_));
    return value.data_ != nullptr;
}

UserMetadata::UserMetadata(void *data) : Metadata(data)
{
}
UserMetadata::~UserMetadata() = default;
int UserMetadata::metaType() const
{
    return data_ ? static_cast<NvDsUserMeta *>(data_)->base_meta.meta_type : 0;
}
void UserMetadata::setMetaType(int type)
{
    if (data_)
        static_cast<NvDsUserMeta *>(data_)->base_meta.meta_type = static_cast<NvDsMetaType>(type);
}
void *UserMetadata::userData() const
{
    return data_ ? static_cast<NvDsUserMeta *>(data_)->user_meta_data : nullptr;
}
void UserMetadata::setUserData(void *value, void *(*copy)(void *, void *),
                               void (*release)(void *, void *))
{
    if (!data_)
        return;
    auto *meta = static_cast<NvDsUserMeta *>(data_);
    meta->user_meta_data = value;
    meta->base_meta.copy_func = copy;
    meta->base_meta.release_func = release;
}
EventMessageUserMetadata::EventMessageUserMetadata(void *data) : UserMetadata(data)
{
}
EventMessageUserMetadata::~EventMessageUserMetadata() = default;
ClassifierMetadata::ClassifierMetadata(void *data) : Metadata(data)
{
}
ClassifierMetadata::~ClassifierMetadata() = default;
unsigned int ClassifierMetadata::nLabels() const
{
    return data_ ? static_cast<NvDsClassifierMeta *>(data_)->num_labels : 0;
}
std::string ClassifierMetadata::getLabel(unsigned int nth) const
{
    if (!data_)
        return {};
    unsigned int index = 0;
    for (GList *item = static_cast<NvDsClassifierMeta *>(data_)->label_info_list; item;
         item = item->next, ++index) {
        if (index != nth)
            continue;
        auto *label = static_cast<NvDsLabelInfo *>(item->data);
        if (!label)
            return {};
        if (label->pResult_label && label->pResult_label[0])
            return label->pResult_label;
        return label->result_label;
    }
    return {};
}

RoiMetadata::RoiMetadata(void *data) : Metadata(data)
{
}
RoiMetadata::~RoiMetadata() = default;
NvOSD_RectParams &RoiMetadata::rectParams() const
{
    return static_cast<NvDsRoiMeta *>(data_)->roi;
}
FrameMetadata RoiMetadata::frameMetadata() const
{
    auto *roi = static_cast<NvDsRoiMeta *>(data_);
    return FrameMetadata(roi ? roi->frame_meta : nullptr);
}
unsigned int RoiMetadata::iterate(const std::function<void(const ClassifierMetadata &)> &fn) const
{
    unsigned int count = 0;
    if (!data_)
        return 0;
    for (GList *item = static_cast<NvDsRoiMeta *>(data_)->classifier_meta_list; item;
         item = item->next) {
        fn(ClassifierMetadata(item->data));
        ++count;
    }
    return count;
}

DisplayMetadata::DisplayMetadata(void *data) : Metadata(data)
{
}
DisplayMetadata::~DisplayMetadata() = default;
bool DisplayMetadata::add(NvOSD_TextParams &params)
{
    if (!data_)
        return false;
    auto *meta = static_cast<NvDsDisplayMeta *>(data_);
    if (meta->num_labels >= MAX_ELEMENTS_IN_DISPLAY_META)
        return false;
    NvOSD_TextParams &dst = meta->text_params[meta->num_labels++];
    dst = params;
    /* The sample builds these strings on the stack. The display pool only
     * frees display_text, so the font name stays interned. */
    dst.display_text = params.display_text ? g_strdup(params.display_text) : nullptr;
    const char *font = params.font_params.font_name ? params.font_params.font_name : "Serif";
    dst.font_params.font_name = const_cast<char *>(g_intern_string(font));
    return true;
}

PreprocessBatchUserMetadata::PreprocessBatchUserMetadata(void *data) : UserMetadata(data)
{
}
PreprocessBatchUserMetadata::PreprocessBatchUserMetadata(const UserMetadata &user)
    : UserMetadata(user.metaType() == static_cast<int>(NVDS_PREPROCESS_BATCH_META) ? user.userData()
                                                                                   : nullptr)
{
}
PreprocessBatchUserMetadata::~PreprocessBatchUserMetadata() = default;
std::vector<RoiMetadata> PreprocessBatchUserMetadata::getRois() const
{
    std::vector<RoiMetadata> rois;
    if (!data_)
        return rois;
    auto *batch = static_cast<GstNvDsPreProcessBatchMeta *>(data_);
    rois.reserve(batch->roi_vector.size());
    for (auto &roi : batch->roi_vector)
        rois.emplace_back(&roi);
    return rois;
}

void FrameMetadata::append(const DisplayMetadata &value)
{
    if (data_ && value.data_)
        nvds_add_display_meta_to_frame(static_cast<NvDsFrameMeta *>(data_),
                                       static_cast<NvDsDisplayMeta *>(value.data_));
}

unsigned int BatchMetadata::iterate(const std::function<void(const UserMetadata &)> &fn,
                                    int meta_type) const
{
    unsigned int count = 0;
    if (!data_)
        return 0;
    for (GList *item = static_cast<NvDsBatchMeta *>(data_)->batch_user_meta_list; item;
         item = item->next) {
        auto *user = static_cast<NvDsUserMeta *>(item->data);
        if (!user || user->base_meta.meta_type != meta_type)
            continue;
        fn(UserMetadata(user));
        ++count;
    }
    return count;
}
bool BatchMetadata::acquire(DisplayMetadata &value)
{
    if (!data_)
        return false;
    value.data_ = nvds_acquire_display_meta_from_pool(static_cast<NvDsBatchMeta *>(data_));
    return value.data_ != nullptr;
}

void EventMessageUserMetadata::generate(const ObjectMetadata &object, const FrameMetadata &frame,
                                        const std::string sensor, const std::string uri,
                                        const std::vector<std::string> labels)
{
    if (!data_)
        return;
    auto *event = g_new0(NvDsEventMsgMeta, 1);
    event->type = NVDS_EVENT_ENTRY;
    event->objType = event_object_type(object.classId(), labels);
    event->objClassId = object.classId();
    event->sensorId = frame.sourceId();
    event->frameId = frame.frameNum();
    event->confidence = object.confidence();
    event->trackingId = object.objectId();
    const auto &box = object.rectParams();
    event->bbox = {box.top, box.left, box.width, box.height};
    event->objectId = g_strdup_printf("%" G_GUINT64_FORMAT, event->trackingId);
    event->sensorStr = g_strdup(sensor.c_str());
    event->videoPath = g_strdup(uri.c_str());
    auto *now = g_date_time_new_now_utc();
    event->ts = g_date_time_format_iso8601(now);
    g_date_time_unref(now);
    setMetaType(NVDS_EVENT_MSG_META);
    setUserData(event, copy_event, release_event);
}

// UserMetadataTemplate::get() and its copy/free hooks read the user data of
// the NvDsUserMeta through get_().
void UserMetadata::get_(void *&data)
{
    data = userData();
}

namespace {
template <typename F> unsigned int iterate_user(GList *list, int meta_type, const F &fn)
{
    unsigned int count = 0;
    for (GList *item = list; item; item = item->next) {
        auto *user = static_cast<NvDsUserMeta *>(item->data);
        if (!user || user->base_meta.meta_type != meta_type)
            continue;
        fn(UserMetadata(user));
        ++count;
    }
    return count;
}
}  // namespace

unsigned int ObjectMetadata::iterate(const std::function<void(const UserMetadata &)> &fn,
                                     int meta_type) const
{
    return data_ ? iterate_user(static_cast<NvDsObjectMeta *>(data_)->obj_user_meta_list, meta_type,
                                fn)
                 : 0;
}
unsigned int FrameMetadata::iterate(const std::function<void(const UserMetadata &)> &fn,
                                    int meta_type) const
{
    return data_ ? iterate_user(static_cast<NvDsFrameMeta *>(data_)->frame_user_meta_list,
                                meta_type, fn)
                 : 0;
}
bool BatchMetadata::acquire(ObjectMetadata &value)
{
    if (!data_)
        return false;
    value = ObjectMetadata(nvds_acquire_obj_meta_from_pool(static_cast<NvDsBatchMeta *>(data_)));
    return static_cast<bool>(value);
}
void FrameMetadata::append(const ObjectMetadata &value)
{
    if (data_ && value.data_)
        nvds_add_obj_meta_to_frame(static_cast<NvDsFrameMeta *>(data_),
                                   static_cast<NvDsObjectMeta *>(value.data_), nullptr);
}
// acquire(UserMetadataTemplate&): a pool user meta of the given type holding
// `data`; copy and free get the NvDsUserMeta, as NvDsMetaCopyFunc and
// NvDsMetaReleaseFunc do (nvdsmeta.h). Without a batch the data is freed
// through a stand-in meta, as the template allocated it.
UserMetadata BatchMetadata::acquireUserMetadata_(void *data, unsigned int type,
                                                 void *(*copy)(void *, void *),
                                                 void (*free)(void *, void *))
{
    NvDsUserMeta *user =
        data_ ? nvds_acquire_user_meta_from_pool(static_cast<NvDsBatchMeta *>(data_)) : nullptr;
    if (!user) {
        NvDsUserMeta stand_in{};
        stand_in.user_meta_data = data;
        free(&stand_in, nullptr);
        return UserMetadata(nullptr);
    }
    user->user_meta_data = data;
    user->base_meta.meta_type = static_cast<NvDsMetaType>(type);
    user->base_meta.copy_func = copy;
    user->base_meta.release_func = free;
    return UserMetadata(user);
}

// Tracker user metadata, read as deepstream-app's KITTI tracker dump reads it
// (write_kitti_track_output in src/apps/sample_apps/deepstream-app/
// deepstream_app.c): NVDS_OBJ_VISIBILITY holds a float, NVDS_OBJ_IMAGE_FOOT_
// LOCATION two floats, NVDS_TRACKER_PAST_FRAME_META an NvDsTargetMiscDataBatch.
// Metadata of another type reads as absent: -1 there, as that dump prints.
ObjectVisibilityUserMetadata::ObjectVisibilityUserMetadata(void *data) : UserMetadata(data)
{
}
ObjectVisibilityUserMetadata::ObjectVisibilityUserMetadata(const UserMetadata &user)
    : UserMetadata(user)
{
    if (metaType() != NVDS_OBJ_VISIBILITY)
        data_ = nullptr;
}
ObjectVisibilityUserMetadata::~ObjectVisibilityUserMetadata() = default;
float ObjectVisibilityUserMetadata::getVisibility() const
{
    const auto *value = static_cast<const float *>(userData());
    return value ? value[0] : -1.0f;
}
ObjectImageFootLocationUserMetadata::ObjectImageFootLocationUserMetadata(void *data)
    : UserMetadata(data)
{
}
ObjectImageFootLocationUserMetadata::ObjectImageFootLocationUserMetadata(const UserMetadata &user)
    : UserMetadata(user)
{
    if (metaType() != NVDS_OBJ_IMAGE_FOOT_LOCATION)
        data_ = nullptr;
}
ObjectImageFootLocationUserMetadata::~ObjectImageFootLocationUserMetadata() = default;
std::pair<float, float> ObjectImageFootLocationUserMetadata::getImageFootLocation() const
{
    const auto *value = static_cast<const float *>(userData());
    return value ? std::make_pair(value[0], value[1]) : std::make_pair(-1.0f, -1.0f);
}
TrackerPastFrameUserMetadata::TrackerPastFrameUserMetadata(void *data) : UserMetadata(data)
{
}
TrackerPastFrameUserMetadata::TrackerPastFrameUserMetadata(const UserMetadata &user)
    : UserMetadata(user)
{
    if (metaType() != NVDS_TRACKER_PAST_FRAME_META)
        data_ = nullptr;
}
TrackerPastFrameUserMetadata::~TrackerPastFrameUserMetadata() = default;
NvDsTargetMiscDataBatch *TrackerPastFrameUserMetadata::getTrackerMiscDataBatch() const
{
    return static_cast<NvDsTargetMiscDataBatch *>(userData());
}
}  // namespace deepstream
