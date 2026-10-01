/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Optional MIGraphX ReID. NULL / extract-false ⇒ histogram stand-in. */
#ifndef MAINSTREAM_REID_MIGRAPHX_H
#define MAINSTREAM_REID_MIGRAPHX_H

#include "nvdstracker.h"
#include <cstdint>

struct ReidMgx;

ReidMgx *reid_mgx_open(const char *onnx, int c, int h, int w, float scale, const float *offsets3);
void reid_mgx_close(ReidMgx *m);
int reid_mgx_feat_dim(const ReidMgx *m);
bool reid_mgx_extract(ReidMgx *m, const NvMOTFrame *frame, const NvMOTRect &bb, float *out,
                      int out_dim);
/* Counts completed, nonzero model embeddings for the explicit opt-in gate. */
uint64_t reid_mgx_success_count();

#endif
