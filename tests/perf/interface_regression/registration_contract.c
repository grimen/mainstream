/* SPDX-License-Identifier: Apache-2.0 */
/* Registration is process-global and must agree for simultaneous first callers. */
#include <assert.h>
#include <pthread.h>
#include <gst/gst.h>
#include "gstnvdsmeta.h"
#include "gst-nvquery.h"
#include "gst-nvquery-internal.h"
#include "gstnvdsbufferpool.h"
#include "gstnvdsseimeta.h"
static pthread_barrier_t barrier;
static const GstMetaInfo *infos[16][2];
static GType pool_types[16];
static void *worker(void *data)
{
    size_t i = (size_t)data;
    pthread_barrier_wait(&barrier);
    infos[i][0] = nvds_meta_get_info();
    infos[i][1] = gst_video_sei_meta_get_info();
    pool_types[i] = gst_nvds_buffer_pool_get_type();
    pthread_barrier_wait(&barrier);
    GstQuery *query =
        gst_nvquery_image_embedding_new("/tmp/image.png", "model", TRUE, 1., 2., 32., 24.);
    const gchar *path = NULL, *model = NULL;
    gboolean bbox = FALSE;
    gdouble left = 0, top = 0, width = 0, height = 0;
    assert(gst_nvquery_image_embedding_parse_request(query, &path, &model, &bbox, &left, &top,
                                                     &width, &height));
    assert(!g_strcmp0(path, "/tmp/image.png") && !g_strcmp0(model, "model"));
    assert(bbox && left == 1. && top == 2. && width == 32. && height == 24.);
    gst_query_unref(query);
    for (unsigned j = 0; j < 1000; ++j) {
        assert(nvds_meta_get_info() == infos[i][0]);
        assert(nvds_meta_api_get_type() == infos[i][0]->api);
        assert(gst_video_sei_meta_get_info() == infos[i][1]);
        assert(gst_video_sei_meta_api_get_type() == infos[i][1]->api);
        assert(gst_nvds_buffer_pool_get_type() == pool_types[i]);
    }
    return NULL;
}
int main(void)
{
    gst_init(NULL, NULL);
    g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_WARNING | G_LOG_LEVEL_CRITICAL);
    assert(!pthread_barrier_init(&barrier, NULL, 16));
    pthread_t threads[16];
    for (size_t i = 0; i < 16; ++i)
        assert(!pthread_create(&threads[i], NULL, worker, (void *)i));
    for (size_t i = 0; i < 16; ++i)
        assert(!pthread_join(threads[i], NULL));
    for (size_t i = 0; i < 16; ++i) {
        assert(infos[i][0] && infos[i][0] == infos[0][0]);
        assert(infos[i][1] && infos[i][1] == infos[0][1]);
        assert(pool_types[i] == pool_types[0] && g_type_is_a(pool_types[i], GST_TYPE_BUFFER_POOL));
    }
    pthread_barrier_destroy(&barrier);
    return 0;
}
