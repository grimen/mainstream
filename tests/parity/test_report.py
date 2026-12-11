#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Contract tests for tools/parity/report.py.

The rules come from the report's contract, not its code:
- the features are DeepStream's: every official doc page and every upstream
  app directory needs a row, and a row cannot name a page or app that does
  not exist;
- a feature passes only if every mapped test passed; any failure is a fail;
  a skip or missing run is "not proven"; an empty pattern is "no test".
"""

import os
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/parity"))
import report  # noqa: E402

HEADER = "source\tfeature\ttests\tscope\n"


def write(text: str, suffix: str = ".tsv") -> Path:
    handle = tempfile.NamedTemporaryFile("w", suffix=suffix, delete=False)
    handle.write(text)
    handle.close()
    return Path(handle.name)


def junit(cases: str) -> Path:
    return write(f'<?xml version="1.0"?><testsuite>{cases}</testsuite>', ".xml")


def feature(
    pattern: str, scope: str = "in", source: str = "docs:P.html", name: str = "f"
) -> report.Feature:
    return report.Feature(source, name, pattern, scope, 1)


class LoadFeatures(unittest.TestCase):
    def test_reads_rows_and_skips_comments(self):
        rows = report.load_features(
            write(
                "# note\n"
                + HEADER
                + "docs:A.html\tCopy\tcopy_.*\tin\napp:x/y\tY (needs Z)\t\tout\n"
            )
        )
        self.assertEqual(
            [(r.source, r.pattern, r.scope) for r in rows],
            [("docs:A.html", "copy_.*", "in"), ("app:x/y", "", "out")],
        )

    def test_rejects_wrong_column_count(self):
        with self.assertRaises(SystemExit):
            report.load_features(write(HEADER + "docs:A.html\tCopy\tcopy\n"))

    def test_rejects_unknown_scope(self):
        with self.assertRaises(SystemExit):
            report.load_features(write(HEADER + "docs:A.html\tCopy\tcopy\tmaybe\n"))

    def test_source_must_be_a_doc_page_or_an_app(self):
        with self.assertRaises(SystemExit):
            report.load_features(write(HEADER + "memory\tCopy\tcopy\tin\n"))

    def test_out_and_info_rows_cannot_claim_tests(self):
        for scope in ("out", "info"):
            with self.assertRaises(SystemExit):
                report.load_features(write(HEADER + f"docs:A.html\tX\tx\t{scope}\n"))

    def test_requires_header(self):
        with self.assertRaises(SystemExit):
            report.load_features(write("docs:A.html\tCopy\tcopy\tin\n"))

    def test_section_rows_belong_to_their_page(self):
        row = feature("", source="docs:DS_plugin_gst-nvinfer.html#cluster-mode = 2 | NMS")
        self.assertEqual(row.page, "DS_plugin_gst-nvinfer.html")
        self.assertIsNone(row.app)


class Coverage(unittest.TestCase):
    docs = {"A.html": "Page A", "B.html": "Page B"}
    apps = {"apps/one": "Group"}

    def rows(self, *sources):
        return [feature("", source=s, name=s) for s in sources]

    def test_complete_map_passes(self):
        self.assertEqual(
            report.coverage(
                self.rows("docs:A.html", "docs:B.html#Sec", "app:apps/one"), self.docs, self.apps
            ),
            [],
        )

    def test_doc_page_without_row_is_an_error(self):
        errors = report.coverage(self.rows("docs:A.html", "app:apps/one"), self.docs, self.apps)
        self.assertTrue(any("B.html" in e for e in errors))

    def test_app_without_row_is_an_error(self):
        errors = report.coverage(self.rows("docs:A.html", "docs:B.html"), self.docs, self.apps)
        self.assertTrue(any("apps/one" in e for e in errors))

    def test_row_for_unknown_page_or_app_is_an_error(self):
        base = ("docs:A.html", "docs:B.html", "app:apps/one")
        self.assertTrue(report.coverage(self.rows(*base, "docs:Gone.html"), self.docs, self.apps))
        self.assertTrue(report.coverage(self.rows(*base, "app:apps/gone"), self.docs, self.apps))

    def test_row_may_name_a_whole_tree(self):
        tree = report.UPSTREAM_APPS[0][1]
        rows = self.rows("docs:A.html", "docs:B.html", "app:apps/one", f"app:{tree}")
        self.assertEqual(report.coverage(rows, self.docs, self.apps), [])

    def test_upstream_apps_lists_directories_and_reports_missing_trees(self):
        root = Path(tempfile.mkdtemp())
        (root / "src/apps/sample_apps/deepstream-test1").mkdir(parents=True)
        (root / "src/apps/sample_apps/README.md").write_text("")
        apps, errors = report.upstream_apps(root)
        self.assertEqual(apps, {"src/apps/sample_apps/deepstream-test1": "SDK sample apps"})
        self.assertTrue(any("deepstream_python_apps" in e for e in errors))


class RepositoryMap(unittest.TestCase):
    def test_repository_files_load(self):
        rows = report.load_features()
        docs = report.load_docs()
        self.assertTrue(any(r.scope == "in" for r in rows))
        self.assertIn("DS_plugin_gst-nvinfer.html", docs)
        self.assertEqual(
            [e for e in report.coverage(rows, docs, {}) if e.startswith("doc page")], []
        )


class Check(unittest.TestCase):
    def test_pattern_matching_no_test_is_an_error(self):
        self.assertTrue(report.check([feature("gone_.*")], ["copy_a"]))

    def test_pattern_must_match_whole_name(self):
        self.assertTrue(report.check([feature("copy")], ["copy_amd"]))

    def test_bad_regex_is_an_error(self):
        self.assertTrue(report.check([feature("copy_(")], ["copy_a"]))

    def test_empty_pattern_is_allowed(self):
        self.assertEqual(report.check([feature("")], ["copy_a"]), [])

    def test_duplicate_feature_is_an_error(self):
        self.assertTrue(report.check([feature("a"), feature("a")], ["a"]))

    def test_opt_in_test_satisfies_its_pattern(self):
        # Registered only when its *_ENABLE_AMD option is ON; the name is known.
        self.assertEqual(report.check([feature("x_amd")], ["copy_a"], opt_in=["x_amd"]), [])

    def test_opt_in_list_does_not_hide_a_wrong_pattern(self):
        self.assertTrue(report.check([feature("y_amd")], ["copy_a"], opt_in=["x_amd"]))


class OptIn(unittest.TestCase):
    def test_reads_the_build_list(self):
        with tempfile.TemporaryDirectory() as build:
            (Path(build) / "opt_in_tests.txt").write_text(
                "SAVANT_COMPAT_ENABLE_AMD\tsavant_compat_template\n"
                "DEWARPER_ENABLE_AMD\tdewarper_amd_accept\n"
            )
            self.assertEqual(
                report.opt_in_tests(Path(build)), ["savant_compat_template", "dewarper_amd_accept"]
            )

    def test_missing_list_is_empty(self):
        with tempfile.TemporaryDirectory() as build:
            self.assertEqual(report.opt_in_tests(Path(build)), [])

    def test_configured_build_lists_every_gated_test(self):
        # A default configure registers none of these; each one is recorded instead.
        build = os.environ.get("PARITY_BUILD")
        if not build:
            self.skipTest("PARITY_BUILD not set")
        names = set(report.opt_in_tests(Path(build)))
        registered = set(
            report.registered_tests(Path(build), os.environ.get("PARITY_CTEST", "ctest"))
        )
        for name in (
            "savant_compat_template",
            "savant_compat_yolov11_seg",
            "sdk_apps_deepstream_test5",
            "can_orientation_acceptance",
            "dewarper_amd_accept",
            "image_meta_amd",
            "infer_tensor_meta_acceptance",
            "ipc_dmabuf_amd_accept",
            "optical_flow_amd_accept",
            "transfer_learning_amd",
        ):
            self.assertTrue(name in names or name in registered, name)


class Judge(unittest.TestCase):
    tests = ["copy_cpu", "copy_amd", "other"]

    def test_all_passed_is_pass(self):
        state, _ = report.judge(
            feature("copy_.*"), self.tests, {"copy_cpu": "pass", "copy_amd": "pass"}
        )
        self.assertEqual(state, "pass")

    def test_skip_is_not_proven(self):
        state, _ = report.judge(
            feature("copy_.*"), self.tests, {"copy_cpu": "pass", "copy_amd": "skip"}
        )
        self.assertEqual(state, "not proven")

    def test_not_run_is_not_proven(self):
        state, matched = report.judge(feature("copy_.*"), self.tests, {"copy_cpu": "pass"})
        self.assertEqual(state, "not proven")
        self.assertIn(("copy_amd", "not run"), matched)

    def test_any_failure_is_fail(self):
        state, _ = report.judge(
            feature("copy_.*"), self.tests, {"copy_cpu": "fail", "copy_amd": "skip"}
        )
        self.assertEqual(state, "fail")

    def test_empty_pattern_is_no_test(self):
        self.assertEqual(report.judge(feature(""), self.tests, {})[0], "no test")

    def test_only_matching_tests_count(self):
        state, matched = report.judge(
            feature("copy_cpu"), self.tests, {"copy_cpu": "pass", "other": "fail"}
        )
        self.assertEqual((state, [t for t, _ in matched]), ("pass", ["copy_cpu"]))


class JunitResults(unittest.TestCase):
    def test_ctest_statuses(self):
        path = junit(
            textwrap.dedent("""
            <testcase name="ok" status="run"/>
            <testcase name="bad" status="fail"><failure message="x"/></testcase>
            <testcase name="skipped" status="notrun"><skipped message="SKIP"/></testcase>
            <testcase name="off" status="disabled"/>
        """)
        )
        self.assertEqual(
            report.junit_results(path),
            {"ok": "pass", "bad": "fail", "skipped": "skip", "off": "skip"},
        )


class Report(unittest.TestCase):
    def test_report_splits_docs_and_apps(self):
        docs = {"P.html": "Gst-copy"}
        apps = {"src/apps/sample_apps/deepstream-test1": "SDK sample apps"}
        rows = [
            feature("copy_.*", name="Copy"),
            feature("", name="Map", source="docs:P.html#Map"),
            feature(
                "test1", name="deepstream-test1", source="app:src/apps/sample_apps/deepstream-test1"
            ),
            feature("", "out", name="Depth camera (needs RealSense)", source="docs:Q.html"),
            feature("", "info", name="Installation", source="docs:I.html"),
        ]
        text = report.report(
            rows,
            ["copy_cpu", "test1", "build_check"],
            {"copy_cpu": "pass", "test1": "fail"},
            docs,
            apps,
        )
        self.assertIn("**Commit:**", text)
        self.assertIn(
            "Documented features: **1 pass · 0 fail · 0 not proven · 1 no test** (of 2)", text
        )
        self.assertIn(
            "DeepStream apps: **0 pass · 1 fail · 0 not proven · 0 no test** (of 1)", text
        )
        self.assertIn(f"### [Gst-copy]({report.DOCS_URL}P.html)", text)
        self.assertIn("| Copy | pass |", text)
        self.assertIn("### SDK sample apps", text)
        self.assertIn("- Depth camera (needs RealSense)", text)
        self.assertIn("Installation", text)
        self.assertIn("`build_check`", text.split("## Tests outside the feature map")[1])

    def test_data_counts_docs_and_apps_separately(self):
        rows = [feature("a", name="A"), feature("b", name="B", source="app:x/y")]
        data = report.collect(
            rows,
            ["a", "b"],
            {"a": "pass", "b": "skip"},
            {"P.html": "P"},
            {"x/y": "SDK sample apps"},
        )
        self.assertEqual(data["counts"]["docs"]["pass"], 1)
        self.assertEqual(data["counts"]["apps"]["not proven"], 1)
        self.assertEqual([g["kind"] for g in data["groups"]], ["docs", "apps"])
        self.assertEqual(data["groups"][0]["url"], report.DOCS_URL + "P.html")


if __name__ == "__main__":
    unittest.main()
