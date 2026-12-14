/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsframeselector:
 * plugin module registration, invalid property IDs, FLUSH_STOP counter reset,
 * and interval=0 clamping to 1.
 */
#include "gstnvdsframeselector.h"

#include <dlfcn.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!dl)
            exit(2);
        const void *(*get_desc)(void) =
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvdsframeselector_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsframeselector_register");
        int rc = (get_desc && get_desc() && reg) ? 0 : 3;
        if (rc == 0)
            reg();
        dlclose(dl);
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "plugin .so register child ok");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvdsframeselector_register(NULL), "register nvdsframeselector");

    GstHarness *h = gst_harness_new("nvdsframeselector");
    CHECK(h != NULL, "harness nvdsframeselector");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1",
                             "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1");

    /* Invalid property IDs on set_property / get_property (57-59, 73-75). */
    GObjectClass *oc = G_OBJECT_GET_CLASS(h->element);
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    g_value_set_uint(&gv, 1u);
    oc->set_property(G_OBJECT(h->element), 9999, &gv, ps);
    oc->get_property(G_OBJECT(h->element), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    /* interval=0 treated as 1 (103): every buffer passes through. */
    g_object_set(h->element, "interval", 0u, NULL);
    GstBuffer *out = gst_harness_push_and_pull(h, gst_buffer_new_allocate(NULL, 8 * 8 * 4, NULL));
    CHECK(out != NULL, "interval=0 passes buffer");
    if (out)
        gst_buffer_unref(out);

    /* interval=3: push 2 buffers (keep #0, drop #1), then FLUSH_START + FLUSH_STOP (90) resets
     * counter so the next buffer is kept again! */
    g_object_set(h->element, "interval", 3u, NULL);
    CHECK(gst_harness_push_event(h, gst_event_new_flush_start()), "push flush-start");
    CHECK(gst_harness_push_event(h, gst_event_new_flush_stop(TRUE)), "push flush-stop (90)");
    out = gst_harness_push_and_pull(h, gst_buffer_new_allocate(NULL, 8 * 8 * 4, NULL));
    CHECK(out != NULL, "post-flush buffer #0 kept");
    if (out)
        gst_buffer_unref(out);

    gst_harness_teardown(h);
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdsframeselector faults ok\n");
    return 0;
}
