// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Pair = std::pair<unsigned, unsigned>;
struct Contract {
    std::string mode;
    std::string variant;
    std::set<Pair> expected;
    std::set<Pair> forbidden;
    std::map<unsigned, std::size_t> distinct_requirements;
    std::size_t minimum_distinct_frames = 0;
    std::string output_name;
    std::size_t output_count = 0;
};

std::vector<std::string> split_tabs(const std::string &line)
{
    std::vector<std::string> fields;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, '\t'))
        fields.push_back(field);
    return fields;
}

unsigned parse_unsigned(std::string_view value, const std::string &context)
{
    unsigned parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
        throw std::runtime_error("invalid unsigned value in " + context + ": " +
                                 std::string(value));
    return parsed;
}

Contract read_contract(const std::string &path)
{
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("cannot open contract: " + path);
    Contract contract;
    std::string line;
    unsigned line_number = 0;
    bool header_seen = false;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty() || line.front() == '#')
            continue;
        if (!header_seen) {
            if (line != "PARALLEL_INFERENCE_CONTRACT_V1")
                throw std::runtime_error("contract header is missing");
            header_seen = true;
            continue;
        }
        const auto fields = split_tabs(line);
        const std::string context = path + ":" + std::to_string(line_number);
        if (fields.size() == 2 && fields[0] == "mode") {
            contract.mode = fields[1];
        }
        else if (fields.size() == 2 && fields[0] == "variant") {
            contract.variant = fields[1];
        }
        else if (fields.size() == 2 && fields[0] == "minimum-distinct-frames") {
            contract.minimum_distinct_frames = parse_unsigned(fields[1], context);
        }
        else if (fields.size() == 3 && fields[0] == "require-output") {
            contract.output_name = fields[1];
            contract.output_count = parse_unsigned(fields[2], context);
        }
        else if (fields.size() == 3 && (fields[0] == "expect" || fields[0] == "forbid")) {
            Pair pair{parse_unsigned(fields[1], context), parse_unsigned(fields[2], context)};
            (fields[0] == "expect" ? contract.expected : contract.forbidden).insert(pair);
        }
        else if (fields.size() == 3 && fields[0] == "require-distinct") {
            contract.distinct_requirements[parse_unsigned(fields[1], context)] =
                parse_unsigned(fields[2], context);
        }
        else if (!fields.empty() &&
                 (fields[0] == "model" || fields[0] == "input" || fields[0] == "config")) {
            // Provenance fields are for the hardware runner; the oracle is explicit above.
        }
        else {
            throw std::runtime_error("unknown or malformed contract row at " + context);
        }
    }
    if (!header_seen || contract.mode.empty() || contract.variant.empty() ||
        contract.expected.empty() || contract.minimum_distinct_frames == 0 ||
        contract.output_name.empty() || contract.output_count == 0)
        throw std::runtime_error(
            "contract lacks mode, variant, frame coverage, output, or expectations");
    return contract;
}

struct Trace {
    std::set<Pair> observed;
    std::map<unsigned, std::set<unsigned>> components_by_source;
    std::map<Pair, std::set<unsigned>> frames_by_pair;
    std::vector<std::string> outputs;
    bool eos = false;
};

Trace read_trace(const std::string &path)
{
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("cannot open trace: " + path);
    Trace trace;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty() || line.front() == '#')
            continue;
        if (line == "EOS") {
            trace.eos = true;
            continue;
        }
        const auto fields = split_tabs(line);
        const std::string context = path + ":" + std::to_string(line_number);
        if (fields.size() == 2 && fields[0] == "OUTPUT") {
            trace.outputs.push_back(fields[1]);
            continue;
        }
        if (fields.size() == 3 && fields[0] == "RUNTIME")
            continue;
        if (fields.size() != 4 || fields[0] != "OBJECT")
            throw std::runtime_error("malformed trace row at " + context);
        const unsigned frame = parse_unsigned(fields[1], context);
        const unsigned source = parse_unsigned(fields[2], context);
        const unsigned component = parse_unsigned(fields[3], context);
        trace.observed.emplace(source, component);
        trace.components_by_source[source].insert(component);
        trace.frames_by_pair[{source, component}].insert(frame);
    }
    return trace;
}

int verify(const Contract &contract, const Trace &trace)
{
    bool ok = true;
    if (!trace.eos) {
        std::cerr << "FAIL: " << contract.variant << " trace did not reach EOS\n";
        ok = false;
    }
    const std::size_t named_outputs = static_cast<std::size_t>(
        std::count(trace.outputs.begin(), trace.outputs.end(), contract.output_name));
    if (trace.outputs.size() != contract.output_count || named_outputs != contract.output_count) {
        std::cerr << "FAIL: observed " << trace.outputs.size() << " merged outputs ("
                  << named_outputs << " named " << contract.output_name << "); expected exactly "
                  << contract.output_count << '\n';
        ok = false;
    }
    for (const auto &[source, component] : contract.expected) {
        if (trace.observed.count({source, component}) == 0) {
            std::cerr << "FAIL: missing provenance source=" << source << " component=" << component
                      << '\n';
            ok = false;
        }
        const auto frame_entry = trace.frames_by_pair.find({source, component});
        const std::size_t frame_count =
            frame_entry == trace.frames_by_pair.end() ? 0 : frame_entry->second.size();
        if (frame_count < contract.minimum_distinct_frames) {
            std::cerr << "FAIL: source=" << source << " component=" << component << " covers "
                      << frame_count << " distinct frames; expected at least "
                      << contract.minimum_distinct_frames << '\n';
            ok = false;
        }
    }
    for (const auto &[source, component] : contract.forbidden) {
        if (trace.observed.count({source, component}) != 0) {
            std::cerr << "FAIL: branch metadata copied to unselected source=" << source
                      << " component=" << component << '\n';
            ok = false;
        }
    }
    for (const auto &[source, minimum] : contract.distinct_requirements) {
        const auto found = trace.components_by_source.find(source);
        const std::size_t count =
            found == trace.components_by_source.end() ? 0 : found->second.size();
        if (count < minimum) {
            std::cerr << "FAIL: source=" << source << " has " << count
                      << " distinct component ids; expected at least " << minimum << '\n';
            ok = false;
        }
    }
    if (ok)
        std::cout << "PASS: " << contract.variant
                  << " provenance, source selection, distinct components, and EOS\n";
    return ok ? 0 : 1;
}
}  // namespace

int main(int argc, char **argv)
{
    if (argc != 3) {
        std::cerr << "usage: parallel_inference_contract_verify CONTRACT TRACE\n";
        return 2;
    }
    try {
        return verify(read_contract(argv[1]), read_trace(argv[2]));
    }
    catch (const std::exception &error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 2;
    }
}
