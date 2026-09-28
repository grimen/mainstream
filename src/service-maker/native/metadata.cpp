// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <cstring>
#include "metadata.hpp"
#include "nvdsmeta.h"

namespace deepstream {
namespace {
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
void FrameMetadata::append(const UserMetadata &)
{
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
    value = EventMessageUserMetadata();
    return true;
}

UserMetadata::UserMetadata(void *data) : Metadata(data)
{
}
UserMetadata::~UserMetadata() = default;
EventMessageUserMetadata::EventMessageUserMetadata(void *data) : UserMetadata(data)
{
}
EventMessageUserMetadata::~EventMessageUserMetadata() = default;
void EventMessageUserMetadata::generate(const ObjectMetadata &, const FrameMetadata &,
                                        const std::string, const std::string,
                                        const std::vector<std::string>)
{
}
}  // namespace deepstream
