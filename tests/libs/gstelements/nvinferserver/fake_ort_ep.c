/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Stand-in ONNX Runtime for the CPU contract. Exports only OrtGetApiBase.
 * MAINSTREAM_ORT_FAKE_EP=ok|fail|missing. Trace lines go to
 * MAINSTREAM_ORT_FAKE_TRACE. This is not an inference implementation.
 */
#include "nvinferserver_ort_abi.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *g_slots[MS_ORT_API_SLOTS];
static int g_env_obj;
static int g_opts_obj;
static int g_sess_obj;
static char g_prov_storage[] = "FakeEP";
static char *g_prov_list[1];

static const char *fake_mode(void)
{
    const char *m = getenv("MAINSTREAM_ORT_FAKE_EP");
    return (m && m[0]) ? m : "ok";
}

static void fake_trace(const char *line)
{
    const char *path = getenv("MAINSTREAM_ORT_FAKE_TRACE");
    FILE *f;
    if (!path || !path[0] || !line)
        return;
    f = fopen(path, "a");
    if (!f)
        return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

static void slot_set(int idx, void *fn)
{
    if (idx >= 0 && idx < MS_ORT_API_SLOTS)
        g_slots[idx] = fn;
}

static const char *fake_version(void)
{
    return "fake-1.23.2";
}

static const char *fake_error_message(const void *st)
{
    (void)st;
    return "migraphx ep init failed";
}

static void *fake_create_env_log(void *cb, void *param, int severity, const char *logid, void **out)
{
    (void)cb;
    (void)param;
    (void)severity;
    (void)logid;
    if (out)
        *out = &g_env_obj;
    return NULL;
}

static void *fake_create_opts(void **out)
{
    if (out)
        *out = &g_opts_obj;
    return NULL;
}

static void *fake_add_cfg(void *opts, const char *key, const char *val)
{
    char line[192];
    (void)opts;
    snprintf(line, sizeof line, "config %s=%s", key ? key : "", val ? val : "");
    fake_trace(line);
    return NULL;
}

static void *fake_append_mx(void *opts, const MsOrtMxOpts *mx)
{
    char line[64];
    int id = mx ? mx->device_id : -1;
    (void)opts;
    snprintf(line, sizeof line, "append device_id=%d", id);
    fake_trace(line);
    if (strcmp(fake_mode(), "fail") == 0)
        return (void *)(intptr_t)1;
    return NULL;
}

static void *fake_create_session(const void *env, const char *path, const void *opts, void **out)
{
    (void)env;
    (void)path;
    (void)opts;
    fake_trace("create_session");
    if (out)
        *out = &g_sess_obj;
    return NULL;
}

static void fake_release(void *p)
{
    (void)p;
}

static void *fake_providers(char ***out, int *n)
{
    g_prov_list[0] = g_prov_storage;
    if (out)
        *out = g_prov_list;
    if (n)
        *n = 1;
    return NULL;
}

static void fake_release_providers(char **provs, int n)
{
    (void)provs;
    (void)n;
}

static const void *fake_get_api(uint32_t version)
{
    if (version != MS_ORT_API_VERSION)
        return NULL;
    memset(g_slots, 0, sizeof g_slots);
    slot_set(MS_ORT_GetErrorMessage, (void *)fake_error_message);
    slot_set(MS_ORT_CreateEnvWithCustomLogger, (void *)fake_create_env_log);
    slot_set(MS_ORT_CreateSession, (void *)fake_create_session);
    slot_set(MS_ORT_CreateSessionOptions, (void *)fake_create_opts);
    slot_set(MS_ORT_ReleaseStatus, (void *)fake_release);
    slot_set(MS_ORT_ReleaseSession, (void *)fake_release);
    slot_set(MS_ORT_ReleaseSessionOptions, (void *)fake_release);
    slot_set(MS_ORT_GetAvailableProviders, (void *)fake_providers);
    slot_set(MS_ORT_ReleaseAvailableProviders, (void *)fake_release_providers);
    slot_set(MS_ORT_AddSessionConfigEntry, (void *)fake_add_cfg);
    if (strcmp(fake_mode(), "missing") != 0)
        slot_set(MS_ORT_AppendMIGraphX, (void *)fake_append_mx);
    return g_slots;
}

typedef struct FakeApiBase {
    const void *(*GetApi)(uint32_t version);
    const char *(*GetVersionString)(void);
} FakeApiBase;

static FakeApiBase g_base = {fake_get_api, fake_version};

FakeApiBase *OrtGetApiBase(void)
{
    return &g_base;
}
