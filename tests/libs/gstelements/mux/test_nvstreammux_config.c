/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for the mux config-file wrapper (mux_config.h, #334).
 * Expected values come from the fixture files and the key list / defaults in
 * the forked Apache-2.0 MuxConfigParser (utils/nvstreammux/MuxConfigParser.cpp
 * + include/MuxConfigParser.h) and MUX-CONTRACT.md: every key of the
 * [property] and [source-config-N] groups must reach the caller, for any N.
 */
#include <stdio.h>
#include <string.h>
#include <glib.h>
#include "mux_config.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifndef MUX_TEST_FIXTURE_DIR
#define MUX_TEST_FIXTURE_DIR "."
#endif

static gchar *fixture(const gchar *name)
{
    return g_build_filename(MUX_TEST_FIXTURE_DIR, name, NULL);
}

/* Same assertions for the YAML and the INI spelling of one file. */
static void check_all_keys(const gchar *name)
{
    gchar *path = fixture(name);
    GstNvMuxParsedConfig c;
    memset(&c, 0xa5, sizeof(c));
    CHECK(gst_nv_mux_config_parse(path, 0, &c), "parse all-keys fixture");
    CHECK(c.batch_size == 6, "batch-size");
    CHECK(c.algorithm_type == 2, "algorithm-type");
    CHECK(c.adaptive_batching == FALSE, "adaptive-batching");
    CHECK(c.enable_source_rate_control == TRUE, "enable-source-rate-control");
    CHECK(c.max_fps_control == TRUE, "max-fps-control");
    CHECK(c.overall_max_fps_n == 90 && c.overall_max_fps_d == 2, "overall-max-fps-n/d");
    CHECK(c.overall_min_fps_n == 7 && c.overall_min_fps_d == 3, "overall-min-fps-n/d");
    CHECK(c.max_same_source_frames == 3, "max-same-source-frames");
    CHECK(c.num_sources == 3, "three [source-config-N] groups");

    const GstNvMuxSourceConfig *s0 = gst_nv_mux_config_get_source(&c, 0);
    const GstNvMuxSourceConfig *s1 = gst_nv_mux_config_get_source(&c, 1);
    const GstNvMuxSourceConfig *s5 = gst_nv_mux_config_get_source(&c, 5);
    CHECK(s0 && s1 && s5, "source-config-0/1/5 present");
    CHECK(gst_nv_mux_config_get_source(&c, 2) == NULL, "no source-config-2");
    if (s0) {
        CHECK(s0->source_id == 0, "s0 id");
        CHECK(s0->max_fps_n == 25 && s0->max_fps_d == 1, "s0 max-fps");
        CHECK(s0->min_fps_n == 10 && s0->min_fps_d == 1, "s0 min-fps");
        CHECK(s0->priority == 4, "s0 priority");
        CHECK(s0->max_num_frames_per_batch == 2, "s0 max-num-frames-per-batch");
    }
    if (s1) {
        CHECK(s1->source_id == 1, "s1 id");
        CHECK(s1->max_fps_n == 50 && s1->max_fps_d == 2, "s1 max-fps");
        CHECK(s1->min_fps_n == 12 && s1->min_fps_d == 2, "s1 min-fps");
        CHECK(s1->priority == 1, "s1 priority");
        CHECK(s1->max_num_frames_per_batch == 3, "s1 max-num-frames-per-batch");
    }
    if (s5) {
        CHECK(s5->source_id == 5, "s5 id");
        CHECK(s5->max_fps_n == 15 && s5->max_fps_d == 1, "s5 max-fps");
        CHECK(s5->min_fps_n == 5 && s5->min_fps_d == 1, "s5 min-fps");
        CHECK(s5->priority == 0, "s5 priority");
        CHECK(s5->max_num_frames_per_batch == 4, "s5 max-num-frames-per-batch");
    }
    gst_nv_mux_config_clear(&c);
    CHECK(c.sources == NULL && c.num_sources == 0, "clear releases the source list");
    gst_nv_mux_config_clear(&c); /* idempotent */
    g_free(path);
}

/* MuxConfigParser.h NVSTREAMMUX_DEFAULT_PROP_GROUP_* apply to every common key
 * the file does not set, also when the [property] group is absent. */
static void test_defaults_without_property_group(void)
{
    gchar *path = fixture("mux_config_sources_only.txt");
    GstNvMuxParsedConfig c;
    memset(&c, 0xa5, sizeof(c)); /* poison: defaults must be written, not inherited */
    CHECK(gst_nv_mux_config_parse(path, 4, &c), "parse sources-only fixture");
    CHECK(c.batch_size == 4, "no [property]: preset batch-size kept");
    CHECK(c.algorithm_type == 1, "default algorithm-type 1 (round-robin)");
    CHECK(c.adaptive_batching == TRUE, "default adaptive-batching 1");
    CHECK(c.enable_source_rate_control == FALSE, "default enable-source-rate-control 0");
    CHECK(c.max_fps_control == FALSE, "default max-fps-control 0");
    CHECK(c.overall_max_fps_n == 120 && c.overall_max_fps_d == 1, "default overall-max-fps 120/1");
    CHECK(c.overall_min_fps_n == 5 && c.overall_min_fps_d == 1, "default overall-min-fps 5/1");
    CHECK(c.max_same_source_frames == 1, "default max-same-source-frames 1");
    CHECK(c.num_sources == 1, "one source group");
    const GstNvMuxSourceConfig *s0 = gst_nv_mux_config_get_source(&c, 0);
    CHECK(s0 != NULL, "source-config-0 present");
    if (s0) {
        CHECK(s0->priority == 2, "s0 priority from file");
        CHECK(s0->max_fps_n == 60 && s0->max_fps_d == 1, "s0 default max-fps 60/1");
        CHECK(s0->min_fps_n == 30 && s0->min_fps_d == 1, "s0 default min-fps 30/1");
    }
    gst_nv_mux_config_clear(&c);
    g_free(path);
}

static void test_batch_size_precedence(void)
{
    GstNvMuxParsedConfig c;
    gchar *path = fixture("mux_config_no_batch.yml");
    CHECK(gst_nv_mux_config_parse(path, 7, &c), "parse no-batch fixture");
    CHECK(c.batch_size == 7, "file without batch-size keeps preset batch-size");
    gst_nv_mux_config_clear(&c);
    CHECK(gst_nv_mux_config_parse(path, 0, &c), "parse no-batch fixture, preset 0");
    CHECK(c.batch_size == 1, "file without batch-size, preset 0: default 1");
    gst_nv_mux_config_clear(&c);
    g_free(path);
    path = fixture("mux_config_all_keys.yml");
    CHECK(gst_nv_mux_config_parse(path, 7, &c), "parse all-keys fixture, preset 7");
    CHECK(c.batch_size == 6, "file batch-size overrides preset");
    gst_nv_mux_config_clear(&c);
    g_free(path);
}

static void test_bad_input(void)
{
    GstNvMuxParsedConfig c;
    CHECK(!gst_nv_mux_config_parse(NULL, 0, &c), "NULL path rejected");
    CHECK(!gst_nv_mux_config_parse("/nonexistent/mux.yml", 0, &c), "missing file rejected");
    CHECK(gst_nv_mux_config_get_source(NULL, 0) == NULL, "get_source(NULL) is NULL");
    gst_nv_mux_config_clear(NULL);
}

int main(void)
{
    check_all_keys("mux_config_all_keys.yml");
    check_all_keys("mux_config_all_keys.txt");
    test_defaults_without_property_group();
    test_batch_size_precedence();
    test_bad_input();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_config: all checks passed\n");
    return 0;
}
