/* SPDX-License-Identifier: Apache-2.0 */
/* Copy/release and SEI-add postconditions. A copy must be a new payload,
 * later copies must keep their own payload, and release must clear the
 * caller pointer. SEI add must attach a zeroed meta and leave a NULL buffer
 * untouched. */
#include "gstnvdsseimeta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include "nvdsmeta.h"
#include <cstdio>
#include <cstring>

static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "FAIL %s\n", (m));                                                \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)

static NvDsMetaCompLatency sample(const char *name, guint source)
{
    NvDsMetaCompLatency payload;
    std::memset(&payload, 0, sizeof payload);
    std::snprintf(payload.component_name, MAX_COMPONENT_LEN, "%s", name);
    payload.in_system_timestamp = 11.5;
    payload.out_system_timestamp = 12.5;
    payload.source_id = source;
    payload.frame_num = 42;
    payload.pad_index = 3;
    payload.num_sub_comps = 1;
    std::snprintf(payload.sub_comp_latencies[0].sub_comp_name, MAX_COMPONENT_LEN, "sub-%s", name);
    payload.sub_comp_latencies[0].in_system_timestamp = 1.25;
    payload.sub_comp_latencies[0].out_system_timestamp = 1.75;
    return payload;
}

static void test_copy_release(void)
{
    NvDsMetaCompLatency first = sample("comp-a", 3);
    NvDsUserMeta um;
    std::memset(&um, 0, sizeof um);
    um.user_meta_data = &first;
    NvDsMetaCompLatency *copy = (NvDsMetaCompLatency *)nvds_copy_latency_meta(&um, NULL);
    CHECK(copy && copy != &first, "copy returns a distinct payload");
    CHECK(copy && std::memcmp(copy, &first, sizeof first) == 0, "copy keeps subcomponent fields");
    std::snprintf(first.component_name, MAX_COMPONENT_LEN, "mutated");
    first.sub_comp_latencies[0].in_system_timestamp = 9.0;
    CHECK(copy && std::strcmp(copy->component_name, "comp-a") == 0,
          "copy does not alias the source");
    CHECK(copy && copy->sub_comp_latencies[0].in_system_timestamp == 1.25,
          "subcomponent timestamp is independent");

    NvDsUserMeta owned = um;
    owned.user_meta_data = copy;
    nvds_release_latency_meta(&owned, NULL);
    CHECK(owned.user_meta_data == NULL, "release clears the caller pointer");
    nvds_release_latency_meta(NULL, NULL);
    NvDsUserMeta empty;
    std::memset(&empty, 0, sizeof empty);
    nvds_release_latency_meta(&empty, NULL);
    CHECK(empty.user_meta_data == NULL, "release of an empty payload stays empty");

    NvDsMetaCompLatency second = sample("comp-b", 8);
    um.user_meta_data = &second;
    NvDsMetaCompLatency *again = (NvDsMetaCompLatency *)nvds_copy_latency_meta(&um, NULL);
    CHECK(again && std::memcmp(again, &second, sizeof second) == 0,
          "later copy takes the new payload");
    CHECK(again && std::strcmp(again->component_name, "comp-b") == 0, "later copy name");
    CHECK(again && again->source_id == 8, "later copy source id");
    owned.user_meta_data = again;
    nvds_release_latency_meta(&owned, NULL);
    CHECK(owned.user_meta_data == NULL, "second release clears the pointer");

    CHECK(nvds_copy_latency_meta(NULL, NULL) == NULL, "null user meta does not copy");
    empty.user_meta_data = NULL;
    CHECK(nvds_copy_latency_meta(&empty, NULL) == NULL, "null payload does not copy");
}

static void test_sei_add(void)
{
    gst_init(NULL, NULL);
    CHECK(gst_buffer_add_video_sei_meta(NULL) == NULL, "null buffer adds no SEI meta");
    GstBuffer *buffer = gst_buffer_new();
    GstVideoSEIMeta *meta = gst_buffer_add_video_sei_meta(buffer);
    CHECK(meta != NULL, "add returns the attached meta");
    CHECK(meta && gst_buffer_get_video_sei_meta(buffer) == meta,
          "get returns the meta add attached");
    CHECK(meta && meta->sei_metadata_type == 0 && meta->sei_metadata_size == 0 &&
              meta->sei_metadata_ptr == NULL,
          "new SEI meta is zeroed");
    char *payload = (char *)g_memdup2("sei!", 4);
    meta->sei_metadata_type = 7;
    meta->sei_metadata_size = 4;
    meta->sei_metadata_ptr = payload;
    CHECK(gst_buffer_get_video_sei_meta(buffer)->sei_metadata_ptr == payload,
          "attached metadata retains its assigned payload");
    CHECK(std::memcmp(payload, "sei!", 4) == 0, "caller payload bytes stay intact");
    gst_buffer_unref(buffer);
}

static gpointer sei_worker(gpointer unused)
{
    (void)unused;
    for (unsigned i = 0; i < 128; ++i) {
        GstBuffer *buffer = gst_buffer_new();
        GstVideoSEIMeta *meta = gst_buffer_add_video_sei_meta(buffer);
        g_assert(meta && !meta->sei_metadata_ptr && !meta->sei_metadata_size);
        g_assert(gst_buffer_get_video_sei_meta(buffer) == meta);
        gst_buffer_unref(buffer);
    }
    return NULL;
}

static void test_concurrent_sei_add(void)
{
    GThread *threads[8];
    for (auto &thread : threads)
        thread = g_thread_new("sei-first-use", sei_worker, NULL);
    for (auto thread : threads)
        g_thread_join(thread);
}

int main(void)
{
    gst_init(NULL, NULL);
    test_concurrent_sei_add();
    test_copy_release();
    test_sei_add();
    if (fails)
        std::fprintf(stderr, "%d postcondition checks failed\n", fails);
    return fails ? 1 : 0;
}
