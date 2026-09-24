/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-app CLI (packets #208, #378). The option set, runtime keys
 * and exit messages follow the Apache deepstream_app_main.c:
 *   -c/--cfg-file, -i/--input-uri, -t/--tiledtext, -v/--version,
 *   --version-all; runtime h/p/r/q on stdin, SIGINT quits;
 *   "Quitting" then "App run successful" | "App run failed".
 */
#include "mainstream_app.h"

#include "nvds_version.h"

#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

static void print_version(gboolean all)
{
    printf("deepstream-app version %d.%d.%d\n", NVDS_VERSION_MAJOR, NVDS_VERSION_MINOR,
           NVDS_VERSION_MICRO);
    printf("DeepStreamSDK %d.%d.%d (mainstream)\n", NVDS_VERSION_MAJOR, NVDS_VERSION_MINOR,
           NVDS_VERSION_MICRO);
    if (all) {
        gchar *gst = gst_version_string();
        printf("%s\n", gst);
        g_free(gst);
    }
}

int main(int argc, char **argv)
{
    gchar **cfg_files = NULL;
    gchar **input_uris = NULL;
    gboolean tiled_text = FALSE, version = FALSE, version_all = FALSE;
    MainstreamAppOptions opts;
    MainstreamAppStats st;
    GError *err = NULL;
    GOptionContext *ctx;
    GOptionEntry entries[] = {
        {"version", 'v', 0, G_OPTION_ARG_NONE, &version, "Print DeepStreamSDK version", NULL},
        {"tiledtext", 't', 0, G_OPTION_ARG_NONE, &tiled_text,
         "Display Bounding box labels in tiled mode", NULL},
        {"version-all", 0, 0, G_OPTION_ARG_NONE, &version_all,
         "Print DeepStreamSDK and dependencies version", NULL},
        {"cfg-file", 'c', 0, G_OPTION_ARG_FILENAME_ARRAY, &cfg_files, "Set the config file", NULL},
        {"input-uri", 'i', 0, G_OPTION_ARG_FILENAME_ARRAY, &input_uris,
         "Set the input uri (file://stream or rtsp://stream)", NULL},
        {NULL}};
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    ctx = g_option_context_new("- DeepStream-compatible reference app (mainstream)");
    g_option_context_add_main_entries(ctx, entries, NULL);
    g_option_context_add_group(ctx, gst_init_get_option_group());
    if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
        fprintf(stderr, "** ERROR: %s\n", err ? err->message : "option parse");
        g_clear_error(&err);
        g_option_context_free(ctx);
        return -1;
    }
    g_option_context_free(ctx);

    if (version || version_all) {
        print_version(version_all);
        return 0;
    }
    if (!cfg_files || !cfg_files[0]) {
        fprintf(stderr, "** ERROR: Specify config file with -c option\n");
        printf("Quitting\nApp run failed\n");
        return -1;
    }
    if (g_strv_length(cfg_files) > 1)
        fprintf(stderr, "** WARN: only the first -c config is run (multiple instances are not "
                        "available yet)\n");

    memset(&opts, 0, sizeof opts);
    memset(&st, 0, sizeof st);
    opts.cfg_file = cfg_files[0];
    opts.input_uri = input_uris ? input_uris[0] : NULL;
    opts.tiled_text = tiled_text;
    opts.interactive = TRUE;
    rc = mainstream_app_run_opts(&opts, &st);

    printf("Quitting\n");
    printf(rc == 0 ? "App run successful\n" : "App run failed\n");
    g_strfreev(cfg_files);
    g_strfreev(input_uris);
    return rc == 0 ? 0 : -1;
}
