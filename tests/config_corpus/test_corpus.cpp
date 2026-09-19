/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * A5 parser-execution harness. Contract (packet A5 + nvinfer-config-keys.txt
 * + parser header DEFAULT_* / NvDsInferContext_ResetInitParams):
 *   - every listed key is in the corpus (mechanical coverage)
 *   - MANIFEST "valid"  → fork INI parser returns TRUE
 *   - MANIFEST "invalid"→ fork INI parser returns FALSE
 *   - MANIFEST "boundary" is executed (no crash); accept/reject is observed
 *   - empty [property] (default-omitted) matches ResetInitParams + parser RGB
 *   - YAML↔INI dump equality on valid INI configs
 *   - fuzz seeds must not crash/hang
 * Parsers are unmodified. CUDA is stubbed only for cpu-ci compile.
 */
#include "parse_host.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <glib.h>
#include <unistd.h>

#ifndef FIXTURE_DIR
#error "FIXTURE_DIR must be defined"
#endif
#ifndef KEYLIST_PATH
#error "KEYLIST_PATH must be defined"
#endif
#ifndef FUZZ_DIR
#error "FUZZ_DIR must be defined"
#endif

static int g_fails = 0;

static void fail(const std::string &msg)
{
    std::cerr << "FAIL: " << msg << "\n";
    g_fails++;
}

static std::string slurp(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::string();
    std::ostringstream o;
    o << in.rdbuf();
    return o.str();
}

static std::vector<std::string> read_keys(const char *path)
{
    std::vector<std::string> keys;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        auto a = line.find('"');
        auto b = line.rfind('"');
        if (a == std::string::npos || b == a)
            continue;
        keys.push_back(line.substr(a + 1, b - a - 1));
    }
    return keys;
}

struct ManifestRow {
    std::string name;
    std::string kind; /* valid | invalid | boundary */
};

static std::vector<ManifestRow> read_manifest(const std::string &path)
{
    std::vector<ManifestRow> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty())
            continue;
        auto tab = line.find('\t');
        if (tab == std::string::npos)
            tab = line.find(' ');
        ManifestRow r;
        if (tab == std::string::npos) {
            r.name = line;
            r.kind = "valid";
        }
        else {
            r.name = line.substr(0, tab);
            r.kind = line.substr(tab + 1);
            while (!r.kind.empty() && std::isspace((unsigned char)r.kind.front()))
                r.kind.erase(r.kind.begin());
            while (!r.kind.empty() && std::isspace((unsigned char)r.kind.back()))
                r.kind.pop_back();
        }
        rows.push_back(r);
    }
    return rows;
}

static bool dump_has(const std::string &dump, const std::string &kv)
{
    std::istringstream in(dump);
    std::string line;
    while (std::getline(in, line)) {
        if (line == kv)
            return true;
    }
    return false;
}

static std::string tmp_path(const std::string &suffix)
{
    char tmpl[] = "/tmp/nvinfer-a5-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return std::string();
    close(fd);
    std::string p = std::string(tmpl) + suffix;
    unlink(tmpl);
    return p;
}

static void write_file(const std::string &path, const std::string &text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
}

/* Section names / prefixes in the key list that are not [property] keys. */
static bool is_section_key(const std::string &k)
{
    return k == "all" || k == "property" || k == "class-attrs-" || k == "class-attrs-all";
}

static void test_coverage(const std::vector<std::string> &keys,
                          const std::vector<ManifestRow> &rows)
{
    std::string joined;
    for (const auto &r : rows)
        joined += r.name + "\n";
    int missing = 0;
    for (const auto &k : keys) {
        if (is_section_key(k))
            continue;
        std::string needle = k;
        for (char &c : needle) {
            if (c == '/')
                c = '-';
        }
        if (joined.find(needle) == std::string::npos) {
            fail("coverage: key not in corpus: " + k);
            missing++;
        }
    }
    std::cout << "coverage: " << keys.size() << " listed keys, " << rows.size()
              << " fixtures, missing=" << missing << "\n";
}

static void test_manifest(const std::vector<ManifestRow> &rows)
{
    const std::string dir = FIXTURE_DIR;
    int n_ok = 0, n_fail = 0, n_bound = 0;
    for (const auto &r : rows) {
        std::string path = dir + "/" + r.name;
        ParseResult pr = nvinfer_parse_file(path.c_str(), ConfigKind::Ini);
        if (r.kind == "valid") {
            if (!pr.ok) {
                fail(r.name + " kind=valid but INI parse failed" +
                     (pr.error.empty() ? "" : (" (" + pr.error + ")")));
            }
            else {
                n_ok++;
            }
        }
        else if (r.kind == "invalid") {
            if (pr.ok) {
                fail(r.name + " kind=invalid but INI parse succeeded (observed accept)");
            }
            else {
                n_fail++;
            }
        }
        else {
            /* boundary: execute only */
            n_bound++;
            (void)pr;
        }
    }
    std::cout << "manifest INI: valid-ok=" << n_ok << " invalid-reject=" << n_fail
              << " boundary-ran=" << n_bound << "\n";
}

static void test_defaults(void)
{
    std::string path = tmp_path(".txt");
    write_file(path, "[property]\n");
    ParseResult pr = nvinfer_parse_file(path.c_str(), ConfigKind::Ini);
    unlink(path.c_str());
    if (!pr.ok) {
        fail("default-omitted [property] did not parse");
        return;
    }
    /* Contract: ResetInitParams + parser sets networkInputFormat=RGB
     * and secondary_reinfer_interval=G_MAXINT. */
    const char *expect[] = {
        "uniqueID=0",     "networkMode=0",   "networkType=0",
        "maxBatchSize=1", "gpuID=0",         "networkScaleFactor=1",
        "autoIncMem=1",   "maxGPUMemPer=99", "outputBufferPoolSize=2",
        "useDLA=0",       "warmupEngine=0",  "useStronglyTyped=0",
        nullptr,
    };
    for (int i = 0; expect[i]; i++) {
        if (!dump_has(pr.dump, expect[i]))
            fail(std::string("default-omitted missing ") + expect[i]);
    }
    if (!dump_has(pr.dump, "networkInputFormat=0")) /* NvDsInferFormat_RGB = 0 */
        fail("default-omitted: parser must set networkInputFormat=RGB");
    std::ostringstream reinfer;
    reinfer << "elem.secondary_reinfer_interval=" << G_MAXINT;
    if (!dump_has(pr.dump, reinfer.str()))
        fail("default-omitted: secondary_reinfer_interval != G_MAXINT");
}

static void test_class_attrs_combo(void)
{
    std::string path = tmp_path(".txt");
    write_file(path, "[property]\n"
                     "gie-unique-id=1\n"
                     "batch-size=1\n"
                     "network-type=0\n"
                     "num-detected-classes=2\n"
                     "cluster-mode=4\n"
                     "\n"
                     "[class-attrs-all]\n"
                     "pre-cluster-threshold=0.25\n"
                     "detected-min-w=8\n"
                     "detected-min-h=8\n"
                     "border-color=1;0;0;1\n"
                     "bg-color=0;1;0;0.5\n"
                     "\n"
                     "[class-attrs-0]\n"
                     "pre-cluster-threshold=0.4\n"
                     "topk=5\n");
    ParseResult pr = nvinfer_parse_file(path.c_str(), ConfigKind::Ini);
    unlink(path.c_str());
    if (!pr.ok) {
        fail("class-attrs combo parse failed");
        return;
    }
    if (!dump_has(pr.dump, "uniqueID=1"))
        fail("class-attrs combo uniqueID");
    if (!dump_has(pr.dump, "numDetectedClasses=2"))
        fail("class-attrs combo numDetectedClasses");
    if (!dump_has(pr.dump, "class.0.preClusterThreshold=0.4"))
        fail("class-attrs-0 must override preClusterThreshold");
    if (!dump_has(pr.dump, "class.1.preClusterThreshold=0.25"))
        fail("class-attrs-all must apply to class 1");
    if (!dump_has(pr.dump, "class.0.topK=5"))
        fail("class-attrs-0 topk");
    if (!dump_has(pr.dump, "elem.class.0.detectionMinWidth=8"))
        fail("class-attrs-all detected-min-w");
    if (!dump_has(pr.dump, "elem.class.0.have_bg_color=1"))
        fail("class-attrs-all bg-color sets have_bg_color");
}

static void test_process_mode(void)
{
    std::string p1 = tmp_path("-p.txt");
    write_file(p1, "[property]\nprocess-mode=1\n");
    ParseResult a = nvinfer_parse_file(p1.c_str(), ConfigKind::Ini);
    unlink(p1.c_str());
    if (!a.ok || !dump_has(a.dump, "elem.process_full_frame=1"))
        fail("process-mode=1 (primary) must set process_full_frame");

    std::string p2 = tmp_path("-s.txt");
    write_file(p2, "[property]\nprocess-mode=2\n");
    ParseResult b = nvinfer_parse_file(p2.c_str(), ConfigKind::Ini);
    unlink(p2.c_str());
    if (!b.ok || !dump_has(b.dump, "elem.process_full_frame=0"))
        fail("process-mode=2 (secondary) must clear process_full_frame");

    std::string p3 = tmp_path("-bad.txt");
    write_file(p3, "[property]\nprocess-mode=3\n");
    ParseResult c = nvinfer_parse_file(p3.c_str(), ConfigKind::Ini);
    unlink(p3.c_str());
    if (c.ok)
        fail("process-mode=3 must be a parse error");
}

static void test_tlt_alias(void)
{
    std::string path = tmp_path(".txt");
    write_file(path, "[property]\n"
                     "tlt-encoded-model=model.etlt\n"
                     "tlt-model-key=abc123\n");
    ParseResult pr = nvinfer_parse_file(path.c_str(), ConfigKind::Ini);
    unlink(path.c_str());
    if (!pr.ok) {
        fail("tlt-* pair must parse");
        return;
    }
    if (!dump_has(pr.dump, "tltEncodedModelFilePath=model.etlt"))
        fail("tlt-encoded-model mapping");
    if (!dump_has(pr.dump, "tltModelKey=abc123"))
        fail("tlt-model-key mapping");
}

static void test_yaml_equiv(const std::vector<ManifestRow> &rows)
{
    const std::string dir = FIXTURE_DIR;
    int compared = 0, skipped = 0;
    for (const auto &r : rows) {
        if (r.kind != "valid")
            continue;
        std::string ipath = dir + "/" + r.name;
        ParseResult ini = nvinfer_parse_file(ipath.c_str(), ConfigKind::Ini);
        if (!ini.ok) {
            skipped++;
            continue;
        }
        std::string yaml = nvinfer_ini_to_yaml(slurp(ipath));
        std::string ypath = tmp_path(".yml");
        write_file(ypath, yaml);
        ParseResult y = nvinfer_parse_file(ypath.c_str(), ConfigKind::Yaml);
        unlink(ypath.c_str());
        if (!y.ok) {
            fail(r.name + " YAML parse failed after INI ok\n--- yaml ---\n" + yaml +
                 (y.error.empty() ? "" : ("\nerr=" + y.error)));
            continue;
        }
        if (ini.dump != y.dump) {
            fail(r.name + " YAML↔INI dump mismatch");
            /* keep going; one mismatch should not hide the rest */
        }
        compared++;
    }
    std::cout << "yaml↔ini: compared=" << compared << " skipped-ini-fail=" << skipped << "\n";
}

static void test_fuzz(void)
{
    /* Seed files plus a few in-memory cases. Crashes/hangs fail the process. */
    std::vector<std::string> files;
    GDir *d = g_dir_open(FUZZ_DIR, 0, nullptr);
    if (d) {
        const gchar *name;
        while ((name = g_dir_read_name(d))) {
            files.push_back(std::string(FUZZ_DIR) + "/" + name);
        }
        g_dir_close(d);
    }
    if (files.empty())
        fail("fuzz dir empty");

    int ran = 0;
    for (const auto &f : files) {
        ConfigKind kind = (f.size() >= 4 && f.compare(f.size() - 4, 4, ".yml") == 0)
                              ? ConfigKind::Yaml
                              : ConfigKind::Ini;
        ParseResult pr = nvinfer_parse_file(f.c_str(), kind);
        (void)pr;
        ran++;
    }

    /* in-memory: invalid utf-8, huge value, duplicate keys, no property */
    std::string p = tmp_path(".txt");
    std::string u8 = "[property]\nbatch-size=";
    u8.push_back((char)0xff);
    u8.push_back((char)0xfe);
    u8 += "\n";
    write_file(p, u8);
    (void)nvinfer_parse_file(p.c_str(), ConfigKind::Ini);

    std::string huge = "[property]\nonnx-file=" + std::string(200000, 'A') + "\n";
    write_file(p, huge);
    (void)nvinfer_parse_file(p.c_str(), ConfigKind::Ini);

    write_file(p, "[property]\nbatch-size=1\nbatch-size=2\n");
    (void)nvinfer_parse_file(p.c_str(), ConfigKind::Ini);

    write_file(p, "[not-property]\nbatch-size=1\n");
    ParseResult np = nvinfer_parse_file(p.c_str(), ConfigKind::Ini);
    if (np.ok)
        fail("fuzz: missing [property] must fail");

    write_file(p, "");
    (void)nvinfer_parse_file(p.c_str(), ConfigKind::Ini);

    unlink(p.c_str());
    std::cout << "fuzz: files=" << ran << " plus in-memory seeds\n";
}

int main(void)
{
    auto keys = read_keys(KEYLIST_PATH);
    auto rows = read_manifest(std::string(FIXTURE_DIR) + "/MANIFEST.txt");
    if (keys.empty()) {
        std::cerr << "no keys in " << KEYLIST_PATH << "\n";
        return 2;
    }
    if (rows.empty()) {
        std::cerr << "empty MANIFEST\n";
        return 2;
    }

    test_coverage(keys, rows);
    test_manifest(rows);
    test_defaults();
    test_class_attrs_combo();
    test_process_mode();
    test_tlt_alias();
    test_yaml_equiv(rows);
    test_fuzz();

    if (g_fails) {
        std::cerr << g_fails << " failure(s)\n";
        return 1;
    }
    std::cout << "nvinfer config corpus: PASS\n";
    return 0;
}
