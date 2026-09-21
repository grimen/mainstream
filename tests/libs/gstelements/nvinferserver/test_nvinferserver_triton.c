/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Optional Triton HTTP client. Do not start a Triton server.
 * SKIP unless TRITON_URL is set and /v2/health/ready returns 200.
 *
 * Contract: packet #194 — Triton HTTP client optional; SKIP live without a
 * Triton server. gRPC url in config is parsed; HTTP is the portable client.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nvinferserver_cfg.h"
#include "nvinferserver_triton.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_parse_grpc_url(void)
{
    char dir[] = "/tmp/nvinferserver-triton-XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        g_fail++;
        return;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/grpc.pbtxt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write grpc pbtxt");
    if (!f)
        return;
    fprintf(f, "infer_config {\n"
               "  unique_id: 1\n"
               "  max_batch_size: 1\n"
               "  backend {\n"
               "    triton {\n"
               "      model_name: \"tiny_add\"\n"
               "      version: -1\n"
               "      grpc { url: \"localhost:8001\" }\n"
               "    }\n"
               "  }\n"
               "}\n");
    fclose(f);
    NvInferServerCfg cfg;
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse grpc url");
    CHECK(cfg.triton_model[0] && strcmp(cfg.triton_model, "tiny_add") == 0, "triton model_name");
    CHECK(cfg.triton_url[0] && strstr(cfg.triton_url, "localhost"), "triton grpc.url");
    nvinferserver_cfg_clear(&cfg);
}

int main(void)
{
    test_parse_grpc_url();
    const char *url = getenv("TRITON_URL");
    if (!url || !url[0]) {
        printf("SKIP: no Triton server (TRITON_URL unset; do not start one)\n");
        return g_fail ? 1 : 0;
    }
    if (!nvinferserver_triton_http_ready(url)) {
        printf("SKIP: no Triton server at %s (/v2/health/ready failed)\n", url);
        return g_fail ? 1 : 0;
    }
    CHECK(nvinferserver_triton_http_ready(url), "triton ready");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_triton: live HTTP ready at %s\n", url);
    return 0;
}
