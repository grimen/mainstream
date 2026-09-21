/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract bbox for the nvinfer custom-parser fixture .so (issue #192).
 * Written from NvDsInferParseCustomFunc / NvDsInferObjectDetectionInfo
 * before the engine caller existed. The test .so returns this box regardless
 * of tensors; nvinfer must attach the same class/left/top/width/height.
 */
#ifndef NVINFER_TEST_PARSE_EXPECT_H
#define NVINFER_TEST_PARSE_EXPECT_H

#define NVINFER_TEST_PARSE_FUNC_NAME "NvDsInferParseCustomTest"
#define NVINFER_TEST_PARSE_CLASS_ID 7u
#define NVINFER_TEST_PARSE_LEFT 10.f
#define NVINFER_TEST_PARSE_TOP 20.f
#define NVINFER_TEST_PARSE_WIDTH 30.f
#define NVINFER_TEST_PARSE_HEIGHT 40.f
#define NVINFER_TEST_PARSE_CONF 0.91f

#endif
