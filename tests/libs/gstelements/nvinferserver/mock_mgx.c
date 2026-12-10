/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "mock_mgx.h"

#include "mgx_api.h"

#include <glib.h>
#include <string.h>
#include <unistd.h>

static MockGraph g_graph;
static unsigned g_runs;
static char g_err[128];

static int m_parse(const char *path, int batch, const int64_t *shape, int32_t n_dim, void **out)
{
    (void)batch;
    (void)shape;
    (void)n_dim;
    if (!path || access(path, R_OK) != 0) {
        g_strlcpy(g_err, "parse: model not readable", sizeof g_err);
        return -1;
    }
    *out = g_path_get_basename(path);
    return 0;
}

static int m_compile(void *prog, ProviderPrecision precision, int offload_copy)
{
    (void)prog;
    (void)precision;
    (void)offload_copy;
    return 0;
}

static void m_destroy(void *prog)
{
    g_free(prog);
}

static int m_run(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
                 int32_t *n_out, int32_t out_cap, void **keep)
{
    /* Shapes must outlive the call: the provider copies them afterwards. */
    static MockOut outs[MOCK_MGX_MAX_OUT];
    int32_t n = 0;
    if (keep)
        *keep = NULL;
    g_runs++;
    memset(outs, 0, sizeof outs);
    if (!g_graph || g_graph((const char *)prog, in, n_in, outs, &n) != 0 || n > out_cap) {
        g_strlcpy(g_err, "run: inputs do not bind", sizeof g_err);
        return -1;
    }
    for (int32_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].name = outs[i].name;
        out[i].ptr = outs[i].data;
        out[i].shape = outs[i].shape;
        out[i].shape_len = outs[i].shape_len;
        out[i].device = outs[i].device;
    }
    *n_out = n;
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

void mock_mgx_install(MockGraph graph)
{
    g_graph = graph;
    g_runs = 0;
    mgx_set_api(&k_mock);
}

unsigned mock_mgx_runs(void)
{
    return g_runs;
}
