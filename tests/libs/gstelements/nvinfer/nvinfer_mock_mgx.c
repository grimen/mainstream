/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvinfer_mock_mgx.h"

#include "mgx_api.h"

#include <glib.h>
#include <string.h>
#include <unistd.h>

NvInferMock g_mock;

static char g_err[64];

static int m_parse(const char *path, int batch, const int64_t *shape, int32_t n_dim, void **out)
{
    (void)shape;
    (void)n_dim;
    if (!path || access(path, R_OK) != 0)
        return -1;
    if (g_mock.fail_parse_above && batch > g_mock.fail_parse_above) {
        g_strlcpy(g_err, "parse: batch baked into the graph", sizeof g_err);
        return -1;
    }
    g_mock.parse_batch = batch;
    *out = g_strdup(path);
    return 0;
}

static int m_compile(void *prog, ProviderPrecision precision, int offload_copy)
{
    (void)prog;
    (void)offload_copy;
    g_mock.compiles++;
    if ((int)precision == g_mock.fail_precision) {
        g_strlcpy(g_err, "compile: precision unsupported", sizeof g_err);
        return -1;
    }
    g_mock.compiled_precision = (int)precision;
    return 0;
}

static void m_destroy(void *prog)
{
    g_free(prog);
}

static int m_run(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
                 int32_t *n_out, int32_t out_cap, void **keep)
{
    if (keep)
        *keep = NULL;
    if (g_mock.accept_input && (!in[0].name || strcmp(in[0].name, g_mock.accept_input) != 0)) {
        g_strlcpy(g_err, "run: input name does not bind", sizeof g_err);
        return -1;
    }
    if (g_mock.model2 && strcmp((const char *)prog, g_mock.model2) == 0) {
        g_mock.runs2++;
        for (int i = 0; i < g_mock.n_outs2; i++) {
            memset(&out[i], 0, sizeof out[i]);
            out[i].name = g_mock.outs2[i].name;
            out[i].ptr = g_mock.outs2[i].data;
            out[i].shape = g_mock.outs2[i].shape;
            out[i].shape_len = g_mock.outs2[i].rank;
            out[i].data_type = g_mock.outs2[i].type;
        }
        *n_out = g_mock.n_outs2;
        return 0;
    }
    g_mock.runs++;
    g_mock.n_in = n_in;
    g_mock.in_rank = in[0].shape_len;
    g_strlcpy(g_mock.in_name, in[0].name ? in[0].name : "", sizeof g_mock.in_name);
    size_t count = 1;
    for (int32_t d = 0; d < in[0].shape_len && d < 8; d++) {
        g_mock.in_shape[d] = in[0].shape[d];
        count *= (size_t)in[0].shape[d];
    }
    g_free(g_mock.in_data);
    g_mock.in_data = g_memdup2(in[0].ptr, count * sizeof(float));
    g_mock.in_count = count;
    if (g_mock.n_outs > out_cap)
        return -1;
    for (int i = 0; i < g_mock.n_outs; i++) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].name = g_mock.outs[i].name;
        out[i].ptr = g_mock.outs[i].data;
        out[i].shape = g_mock.outs[i].shape;
        out[i].shape_len = g_mock.outs[i].rank;
        out[i].data_type = g_mock.outs[i].type;
    }
    *n_out = g_mock.n_outs;
    return 0;
}

static void m_run_release(void *keep)
{
    (void)keep;
}

static const char *m_last_error(void)
{
    return g_err;
}

static const MgxApi k_mock = {
    .parse_onnx = m_parse,
    .compile = m_compile,
    .destroy = m_destroy,
    .run = m_run,
    .run_release = m_run_release,
    .last_error = m_last_error,
};

void mock_reset(void)
{
    for (int i = 0; i < g_mock.n_outs; i++)
        g_free(g_mock.outs[i].data);
    for (int i = 0; i < g_mock.n_outs2; i++)
        g_free(g_mock.outs2[i].data);
    g_free(g_mock.in_data);
    memset(&g_mock, 0, sizeof g_mock);
    g_mock.fail_precision = -1;
    g_mock.compiled_precision = -1;
    mgx_set_api(&k_mock);
}

void mock_output_to(MockOutput *o, const char *name, const int64_t *shape, int32_t rank,
                    const void *data, size_t bytes, ProviderDataType type)
{
    o->name = name;
    memcpy(o->shape, shape, (size_t)rank * sizeof shape[0]);
    o->rank = rank;
    o->data = g_memdup2(data, bytes);
    o->type = type;
}

void mock_output(const char *name, const int64_t *shape, int32_t rank, const void *data,
                 size_t bytes, ProviderDataType type)
{
    mock_output_to(&g_mock.outs[g_mock.n_outs++], name, shape, rank, data, bytes, type);
}
