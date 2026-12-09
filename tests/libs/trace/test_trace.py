# SPDX-License-Identifier: Apache-2.0
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
# fixture.c: leaf() sleeps this long, and middle() calls leaf() twice.
LEAF_SLEEP_NS = 1_000_000


def direct_children(spans):
    """For each span, the spans one level deeper on the same thread that started inside it."""
    children = [[] for _ in spans]
    for child in spans:
        parents = [
            (parent["start_ns"], i)
            for i, parent in enumerate(spans)
            if parent["tid"] == child["tid"]
            and parent["depth"] == child["depth"] - 1
            and parent["start_ns"] <= child["start_ns"]
        ]
        if child["depth"] > 1:
            # Spans at one depth on one thread do not overlap: the latest one to start
            # before the child is the one that was open when the child ran.
            children[max(parents)[1]].append(child)
    return children


class TraceTests(unittest.TestCase):
    def test_recording_contract(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            lib = root / "libtrace.so"
            subprocess.run(
                [
                    "cc",
                    "-shared",
                    "-fPIC",
                    "-std=c11",
                    "-pthread",
                    str(ROOT / "src/libs/trace/trace.c"),
                    "-ldl",
                    "-o",
                    str(lib),
                ],
                check=True,
            )
            component = root / "component.so"
            subprocess.run(
                [
                    "cc",
                    "-shared",
                    "-fPIC",
                    "-g",
                    "-finstrument-functions",
                    str(ROOT / "tests/libs/trace/component.c"),
                    str(lib),
                    "-o",
                    str(component),
                ],
                check=True,
            )
            app = root / "fixture"
            subprocess.run(
                [
                    "cc",
                    "-g",
                    "-O0",
                    "-finstrument-functions",
                    "-fPIE",
                    "-pie",
                    str(ROOT / "tests/libs/trace/fixture.c"),
                    str(lib),
                    str(component),
                    "-pthread",
                    "-o",
                    str(app),
                ],
                check=True,
            )
            for depth, cap in [(0, 100), (1, 100), (8, 100), (8, 2)]:
                prefix = root / f"trace{depth}-{cap}"
                env = dict(
                    os.environ,
                    MAINSTREAM_TRACE_FILE=str(prefix),
                    MAINSTREAM_TRACE_DEPTH=str(depth),
                    MAINSTREAM_TRACE_MAX_EVENTS=str(cap),
                )
                subprocess.run([str(app)], env=env, check=True)
                files = list(root.glob(prefix.name + ".*.jsonl"))
                if depth == 0:
                    self.assertFalse(files)
                    continue
                self.assertEqual(len(files), 1)
                rows = [json.loads(line) for line in files[0].read_text().splitlines()]
                timeline = root / "timeline.json"
                report = subprocess.run(
                    [
                        "python3",
                        str(ROOT / "tests/perf/function_trace/report.py"),
                        str(files[0]),
                        "--chrome",
                        str(timeline),
                    ],
                    capture_output=True,
                    text=True,
                    check=True,
                )
                ranking = json.loads(report.stdout)
                self.assertEqual(
                    len(json.loads(timeline.read_text())["traceEvents"]), len(rows) - 1
                )
                self.assertTrue(
                    any(
                        "leaf" in r["function"] or "main" in r["function"]
                        for r in ranking["functions"]
                    )
                )
                meta = rows[-1]
                spans = rows[:-1]
                self.assertLessEqual(len(spans), cap)
                self.assertTrue(
                    all(
                        1 <= r["depth"] <= depth and 0 <= r["self_ns"] <= r["duration_ns"]
                        for r in spans
                    )
                )
                self.assertTrue(all(r["offset"] >= 0 and r["module"] for r in spans))
                if cap == 2:
                    self.assertGreater(meta["dropped"], 0)
                    continue
                self.assertEqual(meta["dropped"], 0)
                self.assertEqual(len({r["tid"] for r in spans}), 2)
                # The thread that runs main() reports the process id as its thread id.
                on_main = [r for r in spans if r["tid"] == r["pid"]]
                on_worker = [r for r in spans if r["tid"] != r["pid"]]
                if depth == 1:
                    # main() and worker() each call middle(), which sleeps LEAF_SLEEP_NS twice.
                    # Those calls are below the depth limit, so they are not in the trace, but
                    # their time still has to be taken out of the recorded parent's self time.
                    self.assertEqual(len(on_main), 1)
                    hidden = 2 * LEAF_SLEEP_NS
                    self.assertGreaterEqual(
                        on_main[0]["duration_ns"] - on_main[0]["self_ns"], hidden
                    )
                    self.assertGreaterEqual(
                        max(r["duration_ns"] - r["self_ns"] for r in on_worker), hidden
                    )
                if depth == 8:
                    self.assertEqual(len({r["module"] for r in spans}), 2)
                    self.assertGreaterEqual(max(r["depth"] for r in spans), 3)
                    # Nothing in the fixture nests eight deep, so every child is in the trace:
                    # self time is the duration minus the durations of the direct children.
                    children = direct_children(spans)
                    for i, parent in enumerate(spans):
                        self.assertEqual(
                            parent["self_ns"],
                            parent["duration_ns"] - sum(c["duration_ns"] for c in children[i]),
                            parent,
                        )
                    # middle() runs on both threads and calls leaf() twice each time.
                    middles = [
                        kids
                        for kids in children
                        if sum(1 for c in kids if c["duration_ns"] >= LEAF_SLEEP_NS) >= 2
                    ]
                    self.assertGreaterEqual(len(middles), 2)

    def test_exception_restores_depth(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            lib = root / "libtrace.so"
            subprocess.run(
                [
                    "cc",
                    "-shared",
                    "-fPIC",
                    "-std=c11",
                    "-pthread",
                    str(ROOT / "src/libs/trace/trace.c"),
                    "-ldl",
                    "-o",
                    str(lib),
                ],
                check=True,
            )
            app = root / "exceptions"
            subprocess.run(
                [
                    "c++",
                    "-g",
                    "-O0",
                    "-finstrument-functions",
                    str(ROOT / "tests/libs/trace/exception.cpp"),
                    str(lib),
                    "-pthread",
                    "-o",
                    str(app),
                ],
                check=True,
            )
            subprocess.run(
                [str(app)],
                env=dict(os.environ, MAINSTREAM_TRACE_FILE=str(root / "trace")),
                check=True,
            )
            trace = next(root.glob("trace.*.jsonl"))
            report = subprocess.run(
                ["python3", str(ROOT / "tests/perf/function_trace/report.py"), str(trace)],
                capture_output=True,
                text=True,
                check=True,
            )
            functions = json.loads(report.stdout)["functions"]
            offset = next(row["offset"] for row in functions if "after_throw" in row["function"])
            spans = [json.loads(line) for line in trace.read_text().splitlines()]
            self.assertEqual(next(row["depth"] for row in spans if row.get("offset") == offset), 2)

    def test_plugin_in_foreign_host(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            lib = root / "libtrace.so"
            subprocess.run(
                [
                    "cc",
                    "-shared",
                    "-fPIC",
                    "-std=c11",
                    "-pthread",
                    str(ROOT / "src/libs/trace/trace.c"),
                    "-ldl",
                    "-o",
                    str(lib),
                ],
                check=True,
            )
            plugin = root / "plugin.so"
            subprocess.run(
                [
                    "cc",
                    "-shared",
                    "-fPIC",
                    "-g",
                    "-finstrument-functions",
                    str(ROOT / "tests/libs/trace/dlopen_plugin.c"),
                    str(lib),
                    "-o",
                    str(plugin),
                ],
                check=True,
            )
            host = root / "host"
            subprocess.run(
                ["cc", str(ROOT / "tests/libs/trace/dlopen_host.c"), "-ldl", "-o", str(host)],
                check=True,
            )

            def run(label, args, preload):
                env = dict(os.environ, MAINSTREAM_TRACE_FILE=str(root / label))
                env.pop("LD_PRELOAD", None)
                if preload:
                    env["LD_PRELOAD"] = str(lib)
                subprocess.run([str(host), *args], env=env, check=True)
                files = list(root.glob(label + ".*.jsonl"))
                self.assertEqual(len(files), 1)
                rows = [json.loads(line) for line in files[0].read_text().splitlines()]
                report = subprocess.run(
                    ["python3", str(ROOT / "tests/perf/function_trace/report.py"), str(files[0])],
                    capture_output=True,
                    text=True,
                    check=True,
                )
                return files[0], rows[:-1], json.loads(report.stdout), report.stderr

            # Preloading the trace library is the documented way to trace a plugin in a host
            # that was not built with tracing.
            _, spans, ranking, stderr = run("preloaded", [str(plugin)], True)
            self.assertEqual({r["module"] for r in spans}, {str(plugin)})
            self.assertEqual(sorted(r["depth"] for r in spans), [1, 2])
            self.assertFalse(ranking["incomplete"])
            self.assertEqual(ranking["empty_traces"], [])
            self.assertEqual(stderr, "")

            # A trace without a single span must not be reported as a complete profile.
            path, spans, ranking, stderr = run("idle", [], True)
            self.assertEqual(spans, [])
            self.assertTrue(ranking["incomplete"])
            self.assertEqual(ranking["empty_traces"], [str(path)])
            self.assertIn("LD_PRELOAD", stderr)

            # Without the preload the plugin's hooks can bind to the C library's no-op hooks
            # instead of the recorder. Whatever this C library does, the report flags a trace
            # exactly when it holds no spans.
            path, spans, ranking, stderr = run("plain", [str(plugin)], False)
            self.assertEqual(ranking["incomplete"], not spans)
            self.assertEqual(ranking["empty_traces"], [] if spans else [str(path)])


if __name__ == "__main__":
    unittest.main()
