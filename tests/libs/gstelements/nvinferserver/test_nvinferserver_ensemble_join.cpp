/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * ensemble_join.h: join one batch's stream ids with that batch's
 * INFERENCE_COUNT, and render one JSON object per joined result
 * (the record schema of tests/apps/ensemble_join_count).
 */
#include "ensemble_join.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_join()
{
    const uint64_t ids[3] = {4, 9, 2};
    const int32_t counts[3] = {1, 5, 7};
    const uint64_t dup[3] = {4, 9, 4};
    EnsembleJoinRecord out[3];
    size_t n = 99;

    CHECK(ensemble_join(1, 2, ids, 3, counts, 3, out, 3, nullptr) == ENSEMBLE_JOIN_ABSENT,
          "no count pointer");
    CHECK(ensemble_join(1, 2, nullptr, 3, counts, 3, out, 3, &n) == ENSEMBLE_JOIN_ABSENT && n == 0,
          "no stream ids");
    CHECK(ensemble_join(1, 2, ids, 3, nullptr, 3, out, 3, &n) == ENSEMBLE_JOIN_ABSENT, "no counts");
    CHECK(ensemble_join(1, 2, ids, 0, counts, 0, out, 3, &n) == ENSEMBLE_JOIN_ABSENT, "empty");
    CHECK(ensemble_join(1, 2, ids, 3, counts, 2, out, 3, &n) == ENSEMBLE_JOIN_LENGTH, "length");
    /* gst-nvinferserver in object mode puts one entry per object in
     * OPTION_NVDS_SREAM_IDS (gstnvinferserver_impl.cpp addBatchOptions), so a
     * frame with two objects repeats its stream id. The join is positional:
     * every entry keeps its own count. */
    CHECK(ensemble_join(1, 2, dup, 3, counts, 3, out, 3, &n) == ENSEMBLE_JOIN_OK && n == 3,
          "repeated stream id joins");
    for (uint32_t i = 0; i < 3; i++)
        CHECK(out[i].index == i && out[i].stream_id == dup[i] &&
                  out[i].inference_count == counts[i],
              "each object of a repeated stream keeps its own count");
    CHECK(ensemble_join(1, 2, ids, 3, counts, 3, out, 2, &n) == ENSEMBLE_JOIN_NOSPACE, "capacity");
    CHECK(ensemble_join(1, 2, ids, 3, counts, 3, nullptr, 3, &n) == ENSEMBLE_JOIN_NOSPACE,
          "no output");
    CHECK(ensemble_join(1, 2, ids, 3, counts, 3, out, 3, &n) == ENSEMBLE_JOIN_OK && n == 3, "join");
    for (uint32_t i = 0; i < 3; i++) {
        CHECK(out[i].run_id == 1 && out[i].batch_id == 2 && out[i].index == i, "record ids");
        CHECK(out[i].stream_id == ids[i] && out[i].inference_count == counts[i],
              "stream keeps its own count");
    }
}

static void test_observe()
{
    const uint64_t ids[2] = {5, 6};
    const int32_t counts[2] = {3, 4};
    const char *labels[2] = {"a\"b\\c\n", nullptr};
    const std::string want =
        "{\"kind\":\"joined\",\"pid\":7,\"nonce\":\"n\\\"1\",\"run_id\":1,\"batch_id\":2,"
        "\"index\":0,\"stream_id\":5,\"inference_count\":3,\"label\":\"a\\\"b\\\\c\\u000a\"}\n"
        "{\"kind\":\"joined\",\"pid\":7,\"nonce\":\"n\\\"1\",\"run_id\":1,\"batch_id\":2,"
        "\"index\":1,\"stream_id\":6,\"inference_count\":4,\"label\":\"\"}\n";
    std::vector<char> dst(want.size() + 1);
    size_t n = 0;

    CHECK(ensemble_observe(1, 2, 7, "n\"1", ids, 2, counts, 2, labels, dst.data(), dst.size(),
                           &n) == ENSEMBLE_JOIN_OK,
          "observe");
    CHECK(n == 2 && want == dst.data(), "one escaped JSON object per joined stream");
    if (want != dst.data())
        fprintf(stderr, "got: %s\n", dst.data());

    /* Every shorter buffer is NOSPACE. */
    for (size_t cap = 1; cap < dst.size(); cap++) {
        if (ensemble_observe(1, 2, 7, "n\"1", ids, 2, counts, 2, labels, dst.data(), cap,
                             nullptr) != ENSEMBLE_JOIN_NOSPACE) {
            CHECK(0, "short buffer is NOSPACE");
            break;
        }
    }
    CHECK(ensemble_observe(1, 2, 7, "x", ids, 2, counts, 2, labels, nullptr, 64, &n) ==
              ENSEMBLE_JOIN_NOSPACE,
          "no destination");
    CHECK(ensemble_observe(1, 2, 7, "x", ids, 2, counts, 1, labels, dst.data(), dst.size(), &n) ==
              ENSEMBLE_JOIN_LENGTH,
          "join status is returned");
    {
        const uint64_t same[2] = {5, 5};
        CHECK(ensemble_observe(1, 2, 7, "x", same, 2, counts, 2, labels, dst.data(), dst.size(),
                               &n) == ENSEMBLE_JOIN_OK &&
                  n == 2,
              "two objects of one stream are both observed");
    }

    /* No nonce and no labels render empty strings. */
    CHECK(ensemble_observe(0, 0, -1, nullptr, ids, 1, counts, 1, nullptr, dst.data(), dst.size(),
                           nullptr) == ENSEMBLE_JOIN_OK,
          "observe without nonce/labels");
    CHECK(strstr(dst.data(), "\"pid\":-1,\"nonce\":\"\"") && strstr(dst.data(), "\"label\":\"\""),
          "empty nonce and label");

    /* More than 64 streams in one batch. */
    std::vector<uint64_t> many(65);
    std::vector<int32_t> many_counts(65, 1);
    for (size_t i = 0; i < many.size(); i++)
        many[i] = i;
    CHECK(ensemble_observe(1, 1, 1, "x", many.data(), 65, many_counts.data(), 65, nullptr,
                           dst.data(), dst.size(), &n) == ENSEMBLE_JOIN_NOSPACE,
          "65 streams");
}

int main()
{
    test_join();
    test_observe();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_ensemble_join: all checks passed\n");
    return 0;
}
