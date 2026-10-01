// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Optional MIGraphX ReID via InferenceProvider. Missing libmigraphx_c or
// a failed compile returns NULL so the caller keeps the histogram stand-in.
#include "reid_migraphx.h"
#include "reid_crop.h"
#include "provider.h"

#include <sys/stat.h>
#include <atomic>
#include <cstring>
#include <vector>

struct ReidMgx {
    ProviderCtx *ctx = nullptr;
    ProviderProgram *prog = nullptr;
    int c = 3, h = 256, w = 128;
    int feat_dim = 0;
    float scale = 1.f;
    float off[3] = {0.f, 0.f, 0.f};
    std::vector<float> chw;
};

static std::atomic<uint64_t> g_successful_embeddings{0};

uint64_t reid_mgx_success_count()
{
    return g_successful_embeddings.load(std::memory_order_relaxed);
}

ReidMgx *reid_mgx_open(const char *onnx, int c, int h, int w, float scale, const float *offsets3)
{
    if (!onnx || !onnx[0] || c < 1 || h < 1 || w < 1)
        return nullptr;
    struct stat st;
    if (stat(onnx, &st) != 0 || !S_ISREG(st.st_mode))
        return nullptr;
    ProviderConfig pc{};
    pc.model_path = onnx;
    pc.precision = NV_PROV_FP32;
    ProviderCtx *ctx = nullptr;
    if (provider_create(&pc, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK || !ctx)
        return nullptr;
    int64_t shape[4] = {1, c, h, w};
    ProviderProgram *prog = nullptr;
    if (provider_program_get(ctx, shape, 4, 1, &prog) != NV_PROV_OK || !prog) {
        provider_destroy(ctx);
        return nullptr;
    }
    ReidMgx *m = new ReidMgx();
    m->ctx = ctx;
    m->prog = prog;
    m->c = c;
    m->h = h;
    m->w = w;
    m->scale = scale != 0.f ? scale : 1.f;
    if (offsets3) {
        m->off[0] = offsets3[0];
        m->off[1] = offsets3[1];
        m->off[2] = offsets3[2];
    }
    m->chw.resize((size_t)c * (size_t)h * (size_t)w);
    return m;
}

void reid_mgx_close(ReidMgx *m)
{
    if (!m)
        return;
    if (m->ctx)
        provider_destroy(m->ctx);
    delete m;
}

int reid_mgx_feat_dim(const ReidMgx *m)
{
    return m ? m->feat_dim : 0;
}

bool reid_mgx_extract(ReidMgx *m, const NvMOTFrame *frame, const NvMOTRect &bb, float *out,
                      int out_dim)
{
    if (!m || !m->ctx || !m->prog || !out || out_dim < 1)
        return false;
    if (!reid_chw_extract(frame, bb, m->c, m->h, m->w, m->scale, m->off, m->chw.data()))
        return false;
    int64_t shape[4] = {1, m->c, m->h, m->w};
    ProviderTensor in{};
    in.name = "input";
    in.ptr = m->chw.data();
    in.shape = shape;
    in.shape_len = 4;
    ProviderTensor *outs = nullptr;
    int32_t n_out = 0;
    if (provider_run(m->ctx, m->prog, &in, 1, &outs, &n_out) != NV_PROV_OK || !outs || n_out < 1) {
        return false;
    }
    int n = 1;
    if (outs[0].shape && outs[0].shape_len > 0) {
        n = 1;
        for (int i = 0; i < outs[0].shape_len; i++) {
            if (outs[0].shape[i] <= 0) {
                n = 0;
                break;
            }
            n *= (int)outs[0].shape[i];
        }
    }
    const float *src = static_cast<const float *>(outs[0].ptr);
    if (n < 1 || !src) {
        provider_outputs_release(m->ctx, outs);
        return false;
    }
    if (m->feat_dim <= 0)
        m->feat_dim = n;
    int copy = n < out_dim ? n : out_dim;
    memcpy(out, src, (size_t)copy * sizeof(float));
    for (int i = copy; i < out_dim; i++)
        out[i] = 0.f;
    reid_l2norm(out, out_dim);
    provider_outputs_release(m->ctx, outs);
    float mag = 0.f;
    for (int i = 0; i < out_dim; i++)
        mag += out[i] * out[i];
    if (mag <= 1e-8f)
        return false;
    g_successful_embeddings.fetch_add(1, std::memory_order_relaxed);
    return true;
}
