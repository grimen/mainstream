/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Force-included into the fault test's private build of nvds_obj_encode.c:
 * routes the encoder's own libc, thread, surface, metadata-pool and GStreamer
 * calls through stand-ins that can fail an armed call. Only that translation
 * unit sees these macros; the libraries it calls are unchanged. */
#ifndef OBJ_ENCODE_FAULT_HOOKS_H
#define OBJ_ENCODE_FAULT_HOOKS_H

#include <pthread.h>
#include <stdlib.h>
#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"

/* Each stand-in takes the name of the encoder function making the call, so a
 * test arms a failure by call site rather than by the encoder's global call
 * order. */
void *fault_malloc(size_t size, const char *site);
void *fault_calloc(size_t n, size_t size, const char *site);
void fault_free(void *p);
int fault_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a, const char *site);
int fault_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a, const char *site);
int fault_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg,
                         const char *site);
int fault_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batch, NvBufSurfaceCreateParams *params,
                             const char *site);
int fault_NvBufSurfaceDestroy(NvBufSurface *surf);
int fault_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type,
                          const char *site);
NvDsUserMeta *fault_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch, const char *site);
gboolean fault_gst_init_check(int *argc, char ***argv, GError **error, const char *site);

#define malloc(n) fault_malloc((n), __func__)
#define calloc(n, size) fault_calloc((n), (size), __func__)
#define free fault_free
#define pthread_mutex_init(m, a) fault_pthread_mutex_init((m), (a), __func__)
#define pthread_cond_init(c, a) fault_pthread_cond_init((c), (a), __func__)
#define pthread_create(t, a, fn, arg) fault_pthread_create((t), (a), (fn), (arg), __func__)
#define NvBufSurfaceCreate(s, b, p) fault_NvBufSurfaceCreate((s), (b), (p), __func__)
#define NvBufSurfaceDestroy fault_NvBufSurfaceDestroy
#define NvBufSurfaceMap(s, i, p, t) fault_NvBufSurfaceMap((s), (i), (p), (t), __func__)
#define nvds_acquire_user_meta_from_pool(b) fault_nvds_acquire_user_meta_from_pool((b), __func__)
#define gst_init_check(c, v, e) fault_gst_init_check((c), (v), (e), __func__)

#endif
