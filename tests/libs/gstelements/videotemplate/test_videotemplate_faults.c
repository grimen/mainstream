/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsvideotemplate:
 * customlib C & C++ NULL/error/exception boundaries, GstElement property &
 * lifecycle edges, runtime customlib-props, config-file errors, event refusal,
 * HIP fill failure fallback, and plugin registration symbol.
 */
#include "customlib.h"
#include "gstnvdsvideotemplate.h"
#include "nvbufsurface.h"

#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

__attribute__((weak)) extern void __gcov_dump(void);

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_hip_fill = 0;
int __real_gst_nvdsvideotemplate_hip_fill(NvBufSurface *surf, guint gpu_id, unsigned char r,
                                          unsigned char g, unsigned char b, unsigned char a);
int __wrap_gst_nvdsvideotemplate_hip_fill(NvBufSurface *surf, guint gpu_id, unsigned char r,
                                          unsigned char g, unsigned char b, unsigned char a)
{
    if (g_fail_hip_fill)
        return 0;
    return __real_gst_nvdsvideotemplate_hip_fill(surf, gpu_id, r, g, b, a);
}

static void test_customlib_c_and_cxx_edges(GstElement *el)
{
    NvDsCustomLib lib;
    GError *err = NULL;

    /* NULL / invalid guards in customlib.c. */
    CHECK(!nvds_customlib_open(NULL, IDENTITY_LIB, NULL, &err), "open(NULL) -> FALSE");
    nvds_customlib_close(NULL);
    CHECK(nvds_customlib_set_property(NULL, "k", "v") == 1, "set_property(NULL) -> 1");
    CHECK(nvds_customlib_get_compatible_caps(NULL, GST_PAD_SINK, NULL, NULL) == NULL,
          "get_compatible_caps(NULL) -> NULL");
    CHECK(nvds_customlib_query(NULL) == NULL, "query(NULL) -> NULL");
    CHECK(nvds_customlib_query_path("") == NULL, "query_path(\"\") -> NULL");
    CHECK(nvds_customlib_query_path("/nonexistent/customlib.so") == NULL,
          "query_path(missing) -> NULL");

    /* C-ABI libs missing CreateCustomAlgoCtx and returning NULL from CreateCustomAlgoCtx. */
    NvDsCustomLibCreateParams cp;
    memset(&cp, 0, sizeof cp);
    cp.element = GST_BASE_TRANSFORM(el);
    cp.abi = NVDS_CUSTOMLIB_ABI_C;
    CHECK(!nvds_customlib_open(&lib, C_NOCREATE_LIB, &cp, &err) && err != NULL,
          "C-ABI without CreateCustomAlgoCtx fails");
    g_clear_error(&err);
    CHECK(!nvds_customlib_open(&lib, C_NULLCREATE_LIB, &cp, &err) && err != NULL,
          "C-ABI returning NULL ctx fails");
    g_clear_error(&err);

    /* nvds_customlib_bind_cxx NULL lib / NULL params guards. */
    memset(&lib, 0, sizeof lib);
    CHECK(!nvds_customlib_bind_cxx(NULL, &cp, &err) && err != NULL, "bind_cxx(NULL) -> FALSE");
    g_clear_error(&err);
    CHECK(!nvds_customlib_bind_cxx(&lib, &cp, &err) && err != NULL,
          "bind_cxx(unopened lib) -> FALSE");
    g_clear_error(&err);

    cp.abi = NVDS_CUSTOMLIB_ABI_CXX;
    cp.element = NULL;
    CHECK(!nvds_customlib_open(&lib, CXX_FAULT_LIB, &cp, &err) && err != NULL,
          "bind_cxx without element fails");
    g_clear_error(&err);

    /* C++ CreateCustomAlgoCtx throws std::exception and unknown int. */
    cp.element = GST_BASE_TRANSFORM(el);
    setenv("VT_CXX_MODE", "create_std_throw", 1);
    CHECK(!nvds_customlib_open(&lib, CXX_FAULT_LIB, &cp, &err) && err != NULL,
          "CreateCustomAlgoCtx std::exception caught");
    g_clear_error(&err);

    setenv("VT_CXX_MODE", "create_unk_throw", 1);
    CHECK(!nvds_customlib_open(&lib, CXX_FAULT_LIB, &cp, &err) && err != NULL,
          "CreateCustomAlgoCtx non-std throw caught");
    g_clear_error(&err);

    /* C++ SetInitParams throws std::exception, unknown int, and returns false during bind_cxx. */
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16");
    cp.in_caps = caps;
    cp.out_caps = caps;
    const char *init_modes[3] = {"init_std_throw", "init_unk_throw", "init_false"};
    for (size_t i = 0; i < 3; i++) {
        setenv("VT_CXX_MODE", init_modes[i], 1);
        CHECK(!nvds_customlib_open(&lib, CXX_FAULT_LIB, &cp, &err) && err != NULL,
              "bind_cxx SetInitParams failure caught");
        g_clear_error(&err);
    }

    /* Valid C++ open: test NULL ctx on every cxx_* callback + throw from every cxx_* callback +
     * unknown BufferResult + throwing destructor. */
    unsetenv("VT_CXX_MODE");
    CHECK(nvds_customlib_open(&lib, CXX_FAULT_LIB, &cp, &err), "valid C++ fault lib opens");
    g_clear_error(&err);

    /* NULL ctx guards on all 7 cxx_* trampolines. */
    lib.destroy(NULL);
    CHECK(lib.set_property(NULL, "k", "v") == 0, "cxx_set_property(NULL) -> 0");
    CHECK(lib.set_init_params(NULL, &cp) == 0, "cxx_set_init(NULL) -> 0");
    CHECK(lib.handle_event(NULL, NULL) == 0, "cxx_handle_event(NULL) -> 0");
    CHECK(lib.get_compatible_caps(NULL, GST_PAD_SINK, caps, caps) == NULL,
          "cxx_get_caps(NULL) -> NULL");
    CHECK(lib.process(NULL, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "cxx_process(NULL) -> ERROR");
    CHECK(lib.query(NULL) == NULL, "cxx_query(NULL) -> NULL");

    /* Exceptions in SetProperty, SetInitParams, HandleEvent, GetCompatibleCaps, ProcessBuffer,
     * QueryProperties, plus unknown BufferResult and throwing destructor. */
    setenv("VT_CXX_MODE", "prop_throw", 1);
    CHECK(nvds_customlib_set_property(&lib, "k", "v") == 0, "cxx_set_property catch(...)");
    setenv("VT_CXX_MODE", "init_std_throw", 1);
    CHECK(nvds_customlib_set_init_params(&lib, &cp) == 0, "cxx_set_init catch(...)");
    setenv("VT_CXX_MODE", "event_throw", 1);
    CHECK(nvds_customlib_handle_event(&lib, NULL) == 0, "cxx_handle_event catch(...)");
    setenv("VT_CXX_MODE", "caps_throw", 1);
    CHECK(nvds_customlib_get_compatible_caps(&lib, GST_PAD_SINK, caps, caps) == NULL,
          "cxx_get_caps catch(...)");
    setenv("VT_CXX_MODE", "proc_throw", 1);
    CHECK(nvds_customlib_process(&lib, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "cxx_process catch(...)");
    setenv("VT_CXX_MODE", "proc_unknown", 1);
    CHECK(nvds_customlib_process(&lib, NULL) == NVDS_CUSTOM_BUFFER_ERROR,
          "map_result unknown -> ERROR");
    setenv("VT_CXX_MODE", "query_throw", 1);
    CHECK(nvds_customlib_query(&lib) == NULL, "cxx_query catch(...)");

    setenv("VT_CXX_MODE", "dtor_throw", 1);
    nvds_customlib_close(&lib);
    unsetenv("VT_CXX_MODE");
    gst_caps_unref(caps);
}

static void test_plugin_register_child(void)
{
    /* Run in a child before the parent registers GstNvDsVideoTemplate so the shared module's
     * gst_plugin_nvdsvideotemplate_register (plugin.c) registers cleanly with no GType clash. */
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsvideotemplate_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        if (__gcov_dump)
            __gcov_dump();
        _exit(rc);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "child plugin register succeeded");
}

static void test_element_edges_and_plugin(void)
{
    GstElement *el = gst_element_factory_make("nvdsvideotemplate", "vt-fault");
    CHECK(el != NULL, "create nvdsvideotemplate");
    if (!el)
        return;

    test_customlib_c_and_cxx_edges(el);

    /* Invalid property ID on set_property / get_property. */
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    /* Nonexistent config file (143), config file with no-'=' line (153), invalid customlib-props
     * without colon (125, 228), and customlib-abi="c" (299). */
    g_object_set(el, "config-file", "/nonexistent_vt_cfg.txt", NULL);
    g_object_set(el, "customlib-props", "nocolon", NULL);
    g_object_set(el, "customlib-abi", "c", NULL);
    g_object_set(el, "customlib-name", IDENTITY_LIB, NULL);

    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);
    CHECK(btc->start(GST_BASE_TRANSFORM(el)) == TRUE, "start with customlib-abi=c");
    /* Calling start again while algo_open closes previous instance (324-325). */
    CHECK(btc->start(GST_BASE_TRANSFORM(el)) == TRUE, "re-start closes existing algo");

    /* Now switch to CXX_FAULT_LIB for runtime customlib-props (231-239), query without env
     * (276-277), set_caps with invalid abi fallback (370), sink_event returning FALSE (407-408),
     * hip_fill failure (427), and finalize while algo_open (464). */
    g_object_set(el, "customlib-abi", "cxx", "customlib-name", CXX_FAULT_LIB, NULL);
    CHECK(btc->start(GST_BASE_TRANSFORM(el)) == TRUE, "start with CXX_FAULT_LIB");
    g_object_set(el, "customlib-props", "hip-fill:1", NULL);
    g_object_set(el, "customlib-props", "reject:yes", NULL);

    unsetenv("NVDS_CUSTOMLIB");
    gchar *qvals = NULL;
    g_object_get(el, "props-values", &qvals, NULL);
    CHECK(qvals != NULL && strcmp(qvals, "fault-props") == 0,
          "get props-values queries open algo when env unset");
    g_free(qvals);

    /* set_caps with bogus abi falls back to AUTO (370). */
    g_object_set(el, "customlib-abi", "bogus-abi", NULL);
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16");
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), caps, caps) == TRUE, "set_caps bogus abi fallback");
    gst_caps_unref(caps);

    /* sink_event returns FALSE when HandleEvent returns 0 (407-408). */
    setenv("VT_CXX_MODE", "event_false", 1);
    GstEvent *ev =
        gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, gst_structure_new_empty("test-ev"));
    CHECK(btc->sink_event(GST_BASE_TRANSFORM(el), ev) == FALSE, "sink_event refusal returns FALSE");
    unsetenv("VT_CXX_MODE");

    /* hip_fill failure path (427): buffer with CUDA_DEVICE NvBufSurface qdata + wrapped hip_fill
     * returning 0 -> finish_buffer returns GST_FLOW_ERROR. */
    NvBufSurface fake_surf;
    memset(&fake_surf, 0, sizeof fake_surf);
    fake_surf.memType = NVBUF_MEM_CUDA_DEVICE;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              &fake_surf, NULL);
    g_fail_hip_fill = 1;
    /* Use C-ABI start so transform_ip invokes finish_buffer directly. */
    g_object_set(el, "customlib-abi", "c", "customlib-name", IDENTITY_LIB, NULL);
    CHECK(btc->start(GST_BASE_TRANSFORM(el)) == TRUE, "start C-ABI for hip_fill fault");
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), buf) == GST_FLOW_ERROR,
          "hip_fill failure returns GST_FLOW_ERROR");
    g_fail_hip_fill = 0;
    gst_buffer_unref(buf);

    /* Unref while algo_open == TRUE -> hits finalize close branch (464). */
    gst_object_unref(el);

    /* Config file containing a line without '=' (153). */
    char tmpl[] = "/tmp/vt_cfg_XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0, "mkstemp cfg");
    if (fd >= 0) {
        const char *txt = "# comment\nline_without_equals\ngpu-id=0\n";
        (void)write(fd, txt, strlen(txt));
        close(fd);
        GstElement *el2 = gst_element_factory_make("nvdsvideotemplate", "vt-cfg");
        g_object_set(el2, "config-file", tmpl, NULL);
        gst_object_unref(el2);
        unlink(tmpl);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvdsvideotemplate_register(NULL), "register nvdsvideotemplate");
    test_element_edges_and_plugin();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("videotemplate faults ok\n");
    return 0;
}
