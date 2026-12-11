/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * How ONNX Runtime is found, one process per case (the runtime is loaded once
 * per process):
 *   soname  - without MAINSTREAM_ORT_LIB the runtime is found by its soname
 *             (libonnxruntime.so.1) on the library search path;
 *   notort  - a library that does not export OrtGetApiBase is refused;
 *   legacy  - a runtime without the MIGraphX API slot but with the pre-V2
 *             OrtSessionOptionsAppendExecutionProvider_MIGraphX export still
 *             gets the MIGraphX EP on the requested device.
 * Usage: test_nvinferserver_ort_load <case> [library]
 */
#include "nvinferserver_ort.h"
#include "nvinferserver_ort_abi.h"

#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s\n", msg);                                                     \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvInferServerOrtEpOpts opts(const char *lib, int device)
{
    NvInferServerOrtEpOpts o;
    memset(&o, 0, sizeof o);
    o.onnx_path = "/no/such-model.onnx";
    o.lib_path = lib;
    o.device_id = device;
    o.disable_cpu_fallback = 1;
    return o;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    const char *lib = argc > 2 ? argv[2] : NULL;
    unsetenv("MAINSTREAM_ORT_LIB");
    unsetenv("MAINSTREAM_ORT_FAKE_DROP");
    unsetenv("MAINSTREAM_ORT_FAKE_FAIL");
    if (strcmp(mode, "soname") == 0) {
        NvInferServerOrtEpOpts o = opts(NULL, 0);
        NvInferServerOrt *s = NULL;
        CHECK(nvinferserver_ort_available(), "runtime found by soname");
        CHECK(nvinferserver_ort_available(), "a loaded runtime stays available");
        CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_OK && s,
              "EP session from the soname runtime");
        nvinferserver_ort_close(s);
    }
    else if (strcmp(mode, "notort") == 0) {
        NvInferServerOrtEpOpts o = opts(lib, 0);
        NvInferServerOrt *s = (NvInferServerOrt *)0x1;
        CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING && !s,
              "a library without OrtGetApiBase is not a runtime");
        CHECK(strstr(nvinferserver_ort_last_error(), "OrtGetApiBase") != NULL,
              "the error names the missing entry point");
        o.fallback_native = 1;
        CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_FALLBACK_NATIVE,
              "fallback-native still applies");
    }
    else if (strcmp(mode, "legacy") == 0) {
        NvInferServerOrtEpOpts o = opts(lib, 2);
        NvInferServerOrt *s = NULL;
        gchar *trace = NULL;
        char path[] = "/tmp/nvinferserver-ort-legacy-XXXXXX";
        int fd = mkstemp(path);
        if (fd >= 0)
            close(fd);
        setenv("MAINSTREAM_ORT_FAKE_TRACE", path, 1);
        setenv("MAINSTREAM_ORT_FAKE_EP", "missing", 1); /* no MIGraphX API slot */
        CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_OK && s,
              "legacy MIGraphX export gives an EP session");
        CHECK(s && nvinferserver_ort_ep_device_id(s) == 2, "legacy EP on the requested device");
        g_file_get_contents(path, &trace, NULL, NULL);
        CHECK(trace && strstr(trace, "legacy append device_id=2"), "legacy export was called");
        g_free(trace);
        nvinferserver_ort_close(s);
        s = NULL;
        {
            gchar *slot = g_strdup_printf("%d", MS_ORT_AppendMIGraphX);
            setenv("MAINSTREAM_ORT_FAKE_DROP", slot, 1);
            g_free(slot);
        }
        setenv("MAINSTREAM_ORT_FAKE_EP", "fail", 1);
        CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_FAILED && !s,
              "a failing legacy append is an EP failure");
        unlink(path);
    }
    else {
        fprintf(stderr, "usage: %s soname|notort|legacy [library]\n", argv[0]);
        return 2;
    }
    if (g_fail)
        return 1;
    printf("nvinferserver_ort_load %s ok\n", mode);
    return 0;
}
