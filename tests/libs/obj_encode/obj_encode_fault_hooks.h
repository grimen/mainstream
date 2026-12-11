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

void *fault_malloc(size_t size);
void *fault_calloc(size_t n, size_t size);
void fault_free(void *p);
int fault_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a);
int fault_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a);
int fault_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int fault_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batch, NvBufSurfaceCreateParams *params);
int fault_NvBufSurfaceDestroy(NvBufSurface *surf);
int fault_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
NvDsUserMeta *fault_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch);
gboolean fault_gst_init_check(int *argc, char ***argv, GError **error);

#define malloc fault_malloc
#define calloc fault_calloc
#define free fault_free
#define pthread_mutex_init fault_pthread_mutex_init
#define pthread_cond_init fault_pthread_cond_init
#define pthread_create fault_pthread_create
#define NvBufSurfaceCreate fault_NvBufSurfaceCreate
#define NvBufSurfaceDestroy fault_NvBufSurfaceDestroy
#define NvBufSurfaceMap fault_NvBufSurfaceMap
#define nvds_acquire_user_meta_from_pool fault_nvds_acquire_user_meta_from_pool
#define gst_init_check fault_gst_init_check

#endif
