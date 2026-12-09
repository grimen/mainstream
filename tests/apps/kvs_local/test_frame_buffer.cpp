// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors

#include <string>

#include "frame_buffer.h"

int main()
{
    FrameBuffer buffer;
    auto *frame = new video::KinesisVideoFrame();
    frame->size = 1;
    frame->frameData = new uint8_t[1]{7};
    frame->presentationTs = 0;
    std::string uuid = "frame-0";
    auto *wrapped = new VideoFrame{frame, uuid};
    buffer.put_frame(wrapped, true);
    buffer.clear();
    return 0;
}
