// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <string>
#include "source_config.hpp"

int main(int argc, char **argv)
{
    if (argc != 3)
        return 1;
    deepstream::SourceConfig cameras(argv[1]);
    if (!cameras.useCameraBin() || cameras.nCameraSources() != 1)
        return 2;
    const auto camera = cameras.getCameraInfo(0);
    if (camera.camera_type != "V4L2" || camera.camera_width != "640" ||
        camera.camera_height != "480" || camera.camera_fps_n != "30" ||
        camera.camera_fps_d != "1" || camera.camera_v4l2_dev_node != "2")
        return 3;
    deepstream::SourceConfig dynamic(argv[2]);
    if (!dynamic.useMultiUriSrcBin() || dynamic.nSources() != 2)
        return 4;
    return 0;
}
