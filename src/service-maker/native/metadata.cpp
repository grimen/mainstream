// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <algorithm>
#include <cctype>
#include <cstring>
#include "metadata.hpp"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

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
NvBbox_Coords &ObjectMetadata::nvBboxInfo() const
{
    return static_cast<NvDsObjectMeta *>(data_)->detector_bbox_info.org_bbox_coords;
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
}  // namespace deepstream
