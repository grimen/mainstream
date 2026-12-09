/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nvds_yml_parser.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char dir[] = "/tmp/yml-parser-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/app.yml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write yml");
    fprintf(f, "rtsp:\n  location: rtsp://127.0.0.1/stream\n"
               "source:\n"
               "  location: clip.h264\n"
               "colon-source:\n"
               "  location: take:2.h264\n"
               "streammux:\n"
               "  batch-size: 2\n"
               "  batched-push-timeout: 40000\n"
               "  width: 320\n"
               "  height: 240\n"
               "primary-gie:\n"
               "  plugin-type: 0\n"
               "  config-file-path: pgie.yml\n"
               "  unique-id: 7\n"
               "disabled-sink:\n"
               "  enable: 0\n"
               "  location: /tmp/out.mp4\n"
               "encoder:\n"
               "  codec: 2\n");
    fclose(f);

    GstElement *src = gst_element_factory_make("filesrc", NULL);
    CHECK(src != NULL, "filesrc");
    CHECK(nvds_parse_file_source(src, path, "source") == NVDS_YAML_PARSER_SUCCESS, "file_source");
    gchar *loc = NULL;
    g_object_get(src, "location", &loc, NULL);
    CHECK(loc && strstr(loc, "clip.h264"), "location resolved");
    g_free(loc);
    /* a colon in a relative file name does not make it a URI */
    CHECK(nvds_parse_file_source(src, path, "colon-source") == NVDS_YAML_PARSER_SUCCESS,
          "file_source with a colon in its name");
    g_object_get(src, "location", &loc, NULL);
    gchar *want = g_strdup_printf("%s/take:2.h264", dir);
    CHECK(loc && !strcmp(loc, want), "colon file name resolved against the config directory");
    g_free(want);
    g_free(loc);
    CHECK(nvds_parse_rtsp_source(src, path, "rtsp") == NVDS_YAML_PARSER_SUCCESS, "rtsp source");
    g_object_get(src, "location", &loc, NULL);
    CHECK(loc && !strcmp(loc, "rtsp://127.0.0.1/stream"), "URI is not a relative path");
    g_free(loc);
    gst_object_unref(src);

    GstElement *mux = gst_element_factory_make("identity", NULL);
    /* identity has no batch-size; missing props are skipped, still SUCCESS */
    CHECK(nvds_parse_streammux(mux, path, "streammux") == NVDS_YAML_PARSER_SUCCESS,
          "streammux skip unknown");
    gst_object_unref(mux);

    GstElement *infer = gst_element_factory_make("identity", NULL);
    NvDsGieType t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, path, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie_type");
    CHECK(t == NVDS_GIE_PLUGIN_INFER, "plugin-type 0");
    CHECK(nvds_parse_gie(infer, path, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie");
    gst_object_unref(infer);

    GstElement *sink = gst_element_factory_make("filesink", NULL);
    CHECK(nvds_parse_file_sink(sink, path, "disabled-sink") == NVDS_YAML_PARSER_DISABLED,
          "enable 0");
    gst_object_unref(sink);

    CHECK(nvds_parse_streammux(NULL, path, "no-such") == NVDS_YAML_PARSER_ERROR, "missing group");
    CHECK(check_enable_status(path, "streammux") == TRUE, "enable default");
    CHECK(check_enable_status(path, "disabled-sink") == FALSE, "enable 0 status");

    NvDsYamlCodecStatus cs;
    CHECK(nvds_parse_codec_status(path, "encoder", &cs) == NVDS_YAML_PARSER_SUCCESS, "codec");
    CHECK(cs.codec_type == 2, "codec 2");

    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("yml_parser: all checks passed\n");
    return 0;
}
