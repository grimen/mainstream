/* SPDX-License-Identifier: Apache-2.0 */
/* CPU session control only: no image transform is launched. */
#include "nvbufsurftransform.h"
#include <assert.h>
#include <string.h>
static const char *perf_names[] = {"NvBufSurfTransformGetSessionParams",
                                   "NvBufSurfTransformSetSessionParams",
                                   "NvBufSurfTransformSetDefaultSession"};
static const int perf_serial = 1;
struct perf_fixture {
    NvBufSurfTransformConfigParams input, output, defaults;
    NvBufSurfTransform_Error rc;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    memset(f, 0, sizeof(*f));
    f->input.compute_mode = NvBufSurfTransformCompute_GPU;
    assert(NvBufSurfTransformSetDefaultSession() == NvBufSurfTransformError_Success);
    assert(NvBufSurfTransformGetSessionParams(&f->defaults) == NvBufSurfTransformError_Success);
    if (which != 1)
        assert(NvBufSurfTransformSetSessionParams(&f->input) == NvBufSurfTransformError_Success);
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    if (which == 0)
        f->rc = NvBufSurfTransformGetSessionParams(&f->output);
    else if (which == 1)
        f->rc = NvBufSurfTransformSetSessionParams(&f->input);
    else
        f->rc = NvBufSurfTransformSetDefaultSession();
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    assert(f->rc == NvBufSurfTransformError_Success);
    if (which != 0)
        assert(NvBufSurfTransformGetSessionParams(&f->output) == NvBufSurfTransformError_Success);
    if (which != 2) {
        assert(f->output.compute_mode == f->input.compute_mode);
        assert(f->output.gpu_id == f->input.gpu_id &&
               f->output.cuda_stream == f->input.cuda_stream);
    }
    else {
        assert(f->output.compute_mode == f->defaults.compute_mode);
        assert(f->output.gpu_id == f->defaults.gpu_id &&
               f->output.cuda_stream == f->defaults.cuda_stream);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)f;
    (void)which;
    assert(NvBufSurfTransformSetDefaultSession() == NvBufSurfTransformError_Success);
}
#include "bench_driver.h"
