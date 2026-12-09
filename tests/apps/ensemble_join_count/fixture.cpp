/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Drive ensemble_observe from stdin lines:
 *   batch <id> streams <a,b> counts <c,d> labels <x;y>
 * A failed join prints JOIN_ERROR <status> and exits 2.
 */
#include "ensemble_join.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <iostream>
#include <string>
#include <vector>

static std::vector<std::string> split(const std::string &text, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char ch : text) {
        if (ch == sep) {
            out.push_back(cur);
            cur.clear();
        }
        else {
            cur.push_back(ch);
        }
    }
    out.push_back(cur);
    return out;
}

static int field(const std::string &line, const char *key, std::string *value)
{
    std::string token = std::string(key) + " ";
    size_t at = line.find(token);
    if (at == std::string::npos)
        return -1;
    at += token.size();
    size_t end = line.find(" ", at);
    *value = line.substr(at, end == std::string::npos ? std::string::npos : end - at);
    return 0;
}

int main(void)
{
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty() || line[0] == '#')
            continue;
        std::string batch_s, streams_s, counts_s, labels_s, run_s, nonce;
        if (field(line, "batch", &batch_s) != 0 || field(line, "streams", &streams_s) != 0 ||
            field(line, "counts", &counts_s) != 0) {
            fprintf(stderr, "JOIN_ERROR bad-line\n");
            return 2;
        }
        field(line, "labels", &labels_s);
        field(line, "run", &run_s);
        field(line, "nonce", &nonce);
        if (streams_s == "-")
            streams_s.clear();
        if (counts_s == "-")
            counts_s.clear();
        if (labels_s == "-")
            labels_s.clear();
        std::vector<std::string> stream_tok = split(streams_s, ',');
        std::vector<std::string> count_tok = split(counts_s, ',');
        std::vector<std::string> label_tok =
            labels_s.empty() ? std::vector<std::string>() : split(labels_s, ';');
        std::vector<uint64_t> streams;
        std::vector<int32_t> counts;
        std::vector<const char *> labels;
        if (streams_s.empty())
            stream_tok.clear();
        if (counts_s.empty())
            count_tok.clear();
        for (const std::string &tok : stream_tok) {
            if (tok.empty())
                continue;
            streams.push_back(std::strtoull(tok.c_str(), nullptr, 10));
        }
        for (const std::string &tok : count_tok) {
            if (tok.empty())
                continue;
            counts.push_back(static_cast<int32_t>(std::strtol(tok.c_str(), nullptr, 10)));
        }
        for (const std::string &tok : label_tok)
            labels.push_back(tok.c_str());
        char buf[8192];
        size_t nrec = 0;
        uint64_t run_id = run_s.empty() ? 42 : std::strtoull(run_s.c_str(), nullptr, 10);
        uint64_t batch_id = std::strtoull(batch_s.c_str(), nullptr, 10);
        int status = ensemble_observe(
            run_id, batch_id, 99, nonce.empty() ? "fixture" : nonce.c_str(),
            streams.empty() ? nullptr : streams.data(), streams.size(),
            counts.empty() ? nullptr : counts.data(), counts.size(),
            labels.empty() ? nullptr : labels.data(), buf, sizeof buf, &nrec);
        if (status != ENSEMBLE_JOIN_OK) {
            fprintf(stderr, "JOIN_ERROR %d\n", status);
            return 2;
        }
        fputs(buf, stdout);
    }
    return 0;
}
