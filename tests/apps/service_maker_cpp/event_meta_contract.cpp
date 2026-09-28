// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <array>
#include <vector>
#include "metadata.hpp"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

int main()
{
    const std::vector<std::string> labels = {" Person\r", " bicycle ", "person", "road sign\t",
                                             "dog"};
    const std::array<NvDsObjectType, 5> expected = {
        NVDS_OBJECT_TYPE_PERSON, NVDS_OBJECT_TYPE_BICYCLE, NVDS_OBJECT_TYPE_PERSON,
        NVDS_OBJECT_TYPE_ROADSIGN, NVDS_OBJECT_TYPE_CUSTOM};
    NvDsFrameMeta raw_frame{};
    deepstream::FrameMetadata frame(&raw_frame);
    for (unsigned int class_id = 0; class_id < expected.size(); ++class_id) {
        NvDsObjectMeta raw_object{};
        raw_object.class_id = class_id;
        deepstream::ObjectMetadata object(&raw_object);
        NvDsUserMeta raw_user{};
        deepstream::EventMessageUserMetadata user(&raw_user);
        user.generate(object, frame, "sensor", "file:///fixture", labels);
        auto *event = static_cast<NvDsEventMsgMeta *>(raw_user.user_meta_data);
        if (!event || event->objType != expected[class_id])
            return 1;
        raw_user.base_meta.release_func(&raw_user, nullptr);
    }
    return 0;
}
