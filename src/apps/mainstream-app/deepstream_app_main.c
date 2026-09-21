/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "mainstream_app.h"

#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    gchar *cfg = NULL;
    MainstreamAppStats st;
    GError *err = NULL;
    GOptionContext *ctx;
    GOptionEntry entries[] = {
        {"cfg-file", 'c', 0, G_OPTION_ARG_FILENAME, &cfg, "Set the YAML config file", "FILE"},
        {NULL}};
    int rc;

    ctx = g_option_context_new("- YAML-driven DeepStream-compatible pipeline");
    g_option_context_add_main_entries(ctx, entries, NULL);
    g_option_context_add_group(ctx, gst_init_get_option_group());
    if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
        fprintf(stderr, "%s\n", err ? err->message : "option parse");
        g_clear_error(&err);
        g_option_context_free(ctx);
        return 1;
    }
    g_option_context_free(ctx);

    if (!cfg) {
        fprintf(stderr, "usage: deepstream-app -c <config.yml>\n");
        return 1;
    }
    memset(&st, 0, sizeof st);
    rc = mainstream_app_run(cfg, &st);
    g_free(cfg);
    return rc;
}
