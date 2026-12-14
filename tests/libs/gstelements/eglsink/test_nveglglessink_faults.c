/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nveglglessink / nv3dsink:
 * display probing (Wayland relative/absolute/no-XDG, X11 unix:/remote/malformed,
 * socket() failure), backend selection & failure cascade (waylandsink, glimagesink,
 * autovideosink, fakesink, link/add/make failures), runtime property sync,
 * noop_logged repeat, invalid property IDs, registration failure, and plugin module.
 */
#include "gstnveglglessink.h"

#include <dlfcn.h>
#include <errno.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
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

static int g_fail_socket = 0;
static int g_fail_reg = 0;
static int g_fake_wayland_factory = 0;
static int g_hide_glimage = 0;
static int g_fake_autovideo = 0;
static int g_fake_glimage = 0;
static int g_fail_make_name_mode = 0; /* 1=fail glimagesink/autovideosink/fakesink */
static int g_fail_bin_add = 0;
static int g_fail_link = 0;

int __real_socket(int domain, int type, int protocol);
int __wrap_socket(int domain, int type, int protocol)
{
    if (g_fail_socket && domain == AF_UNIX) {
        g_fail_socket = 0;
        errno = EMFILE;
        return -1;
    }
    return __real_socket(domain, type, protocol);
}

GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (name && strcmp(name, "waylandsink") == 0) {
        if (g_fake_wayland_factory)
            return __real_gst_element_factory_find("fakesink");
        return NULL;
    }
    if (name && strcmp(name, "glimagesink") == 0) {
        if (g_hide_glimage)
            return NULL;
        if (g_fake_glimage)
            return __real_gst_element_factory_find("fakesink");
    }
    if (name && strcmp(name, "autovideosink") == 0 && g_fake_autovideo)
        return __real_gst_element_factory_find("fakesink");
    return __real_gst_element_factory_find(name);
}

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_fail_make_name_mode && factoryname &&
        (strcmp(factoryname, "glimagesink") == 0 || strcmp(factoryname, "autovideosink") == 0 ||
         strcmp(factoryname, "fakesink") == 0))
        return NULL;
    if (factoryname && ((g_fake_wayland_factory && strcmp(factoryname, "waylandsink") == 0) ||
                        (g_fake_autovideo && strcmp(factoryname, "autovideosink") == 0) ||
                        (g_fake_glimage && strcmp(factoryname, "glimagesink") == 0)))
        return __real_gst_element_factory_make("fakesink", name);
    return __real_gst_element_factory_make(factoryname, name);
}

gboolean __real_gst_bin_add(GstBin *bin, GstElement *element);
gboolean __wrap_gst_bin_add(GstBin *bin, GstElement *element)
{
    if (g_fail_bin_add) {
        g_fail_bin_add = 0;
        return FALSE;
    }
    return __real_gst_bin_add(bin, element);
}

gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_link) {
        g_fail_link = 0;
        return FALSE;
    }
    return __real_gst_element_link(src, dest);
}

gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_reg && name && strcmp(name, "nveglglessink") == 0) {
        g_fail_reg = 0;
        return FALSE;
    }
    return __real_gst_element_register(plugin, name, rank, type);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nveglglessink_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        _exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nveglglessink_register succeeded in child");
}

static int make_unix_listener(char *path_buf, size_t path_cap)
{
    snprintf(path_buf, path_cap, "/tmp/eglsink_wl_%d.sock", (int)getpid());
    unlink(path_buf);
    int fd = __real_socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un sa = {0};
    sa.sun_family = AF_UNIX;
    g_strlcpy(sa.sun_path, path_buf, sizeof sa.sun_path);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 4) != 0) {
        close(fd);
        unlink(path_buf);
        return -1;
    }
    return fd;
}

static void cycle_ready_null(GstElement *el)
{
    CHECK(gst_element_set_state(el, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "-> READY");
    CHECK(gst_element_set_state(el, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "-> NULL");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();

    /* First registration failure branch (437), then succeed. */
    g_fail_reg = 1;
    CHECK(!gst_nv_eglglessink_register(NULL), "register returns FALSE on first factory failure");
    CHECK(gst_nv_eglglessink_register(NULL), "register succeeds");

    GstElement *el = gst_element_factory_make("nveglglessink", "eglf");
    CHECK(el != NULL, "create nveglglessink");

    /* Invalid property ID on set/get + repeat window-x for log_noop_once early return (146). */
    g_object_set(el, "window-x", 1, NULL);
    g_object_set(el, "window-x", 2, NULL);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    /* Display probing edges:
     * 1) WAYLAND_DISPLAY relative with XDG_RUNTIME_DIR unset (111) + DISPLAY=":abc" (131)
     * 2) WAYLAND_DISPLAY absolute + socket() fail (96, 108) + DISPLAY="unix:0bad" (127, 136)
     * 3) DISPLAY="remote:0" (129 -> TRUE) with graphical backends hidden -> falls back to fakesink.
     */
    setenv("WAYLAND_DISPLAY", "wl-0", 1);
    unsetenv("XDG_RUNTIME_DIR");
    setenv("DISPLAY", ":abc", 1);
    cycle_ready_null(el);

    setenv("WAYLAND_DISPLAY", "/tmp/nonexistent_egl_wl", 1);
    g_fail_socket = 1;
    setenv("DISPLAY", "unix:0bad", 1);
    cycle_ready_null(el);

    /* Overlong AF_UNIX socket path (>= sizeof(sun_path)) -> returns FALSE (89). */
    char long_wl[160];
    memset(long_wl, 'a', sizeof long_wl - 1);
    long_wl[0] = '/';
    long_wl[sizeof long_wl - 1] = '\0';
    setenv("WAYLAND_DISPLAY", long_wl, 1);
    unsetenv("DISPLAY");
    cycle_ready_null(el);

    unsetenv("WAYLAND_DISPLAY");
    setenv("DISPLAY", "remote:0", 1);
    g_hide_glimage = 1;
    g_fake_autovideo = 1;
    cycle_ready_null(el);
    g_hide_glimage = 0;
    g_fake_autovideo = 0;

    /* Live AF_UNIX Wayland socket -> exercise waylandsink success (217-219, 240-241),
     * runtime sync/qos/async updates (285, 290, 295), and duplicate NULL_TO_READY (236). */
    char sock_path[96];
    int lfd = make_unix_listener(sock_path, sizeof sock_path);
    CHECK(lfd >= 0, "AF_UNIX listener created");
    setenv("WAYLAND_DISPLAY", sock_path, 1);
    unsetenv("DISPLAY");

    g_fake_wayland_factory = 1;
    CHECK(gst_element_set_state(el, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "waylandsink backend -> READY");
    g_object_set(el, "sync", FALSE, "qos", TRUE, "async", FALSE, NULL);
    /* Direct NULL_TO_READY while built == TRUE hits build_inner early return (236). */
    CHECK(GST_ELEMENT_GET_CLASS(el)->change_state(el, GST_STATE_CHANGE_NULL_TO_READY) !=
              GST_STATE_CHANGE_FAILURE,
          "re-entrant NULL_TO_READY hits built==TRUE");
    CHECK(gst_element_set_state(el, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "-> NULL");

    /* waylandsink link fails (204-205, 227, 242-243) -> glimagesink hidden (248-249) ->
     * autovideosink succeeds (250-251). */
    g_fail_link = 1;
    g_hide_glimage = 1;
    g_fake_autovideo = 1;
    cycle_ready_null(el);
    g_hide_glimage = 0;
    g_fake_autovideo = 0;

    /* waylandsink bin_add fails (201, 172-173 drop_child unparented) -> glimagesink make fails
     * (223, 252-253) -> autovideosink make fails -> fakesink make fails (258-259, 268). */
    g_fail_bin_add = 1;
    g_fake_glimage = 1;
    g_fake_autovideo = 1;
    g_fail_make_name_mode = 1;
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "all backends failing returns GST_STATE_CHANGE_FAILURE");
    g_fake_wayland_factory = 0;
    g_fake_glimage = 0;
    g_fake_autovideo = 0;
    g_fail_make_name_mode = 0;

    gst_object_unref(el);
    if (lfd >= 0) {
        close(lfd);
        unlink(sock_path);
    }

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nveglglessink faults ok\n");
    return 0;
}
