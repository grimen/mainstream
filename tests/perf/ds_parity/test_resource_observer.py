# SPDX-License-Identifier: Apache-2.0
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class ResourceObserverTests(unittest.TestCase):
    def test_direct_and_dynamic_bindings_aliases_liveness_and_teardown(self):
        if not shutil.which("cc"):
            self.skipTest("native C compiler required")
        harness = Path(__file__).parent
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            observer, stub, binary = root / "observer.so", root / "libstub.so", root / "process"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-shared",
                    "-fPIC",
                    str(harness / "resource_observer.c"),
                    "-ldl",
                    "-pthread",
                    "-o",
                    str(observer),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-shared",
                    "-fPIC",
                    str(harness / "fixtures/resource_observer_stub.c"),
                    "-o",
                    str(stub),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(harness / "fixtures/resource_observer_process.c"),
                    "-L" + str(root),
                    "-lstub",
                    "-Wl,-rpath," + str(root),
                    "-ldl",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            output = root / "resources.jsonl"
            result = subprocess.run(
                [str(binary), str(stub)],
                env=os.environ
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            rows = [json.loads(line) for line in output.read_text().splitlines()]
            self.assertGreaterEqual(len(rows), 2)
            final = rows[-1]
            self.assertEqual(
                final.get("copies"),
                {
                    "sync_calls": 4,
                    "async_calls": 2,
                    "h2h_bytes": 1,
                    "h2d_bytes": 8,
                    "d2h_bytes": 7,
                    "d2d_bytes": 8,
                    "default_bytes": 6,
                    "unknown_bytes": 0,
                },
            )
            totals = [
                row["glibc_heap"]["in_use_bytes"] + row["glibc_heap"]["mmap_bytes"] for row in rows
            ]
            self.assertGreater(
                max(totals) - totals[-1],
                7 * 1024 * 1024,
                "a held then freed 8 MiB host allocation appears in allocator statistics",
            )
            self.assertEqual(final["overflows"], 0)
            self.assertEqual(final["untracked_releases"], 0)
            for name in (
                "hip_device",
                "hip_host",
                "hip_registered_host",
                "hip_events",
                "hip_streams",
                "hip_graphs",
                "hip_execs",
                "hip_external",
                "hip_mappings",
                "surfaces",
                "va_contexts",
                "va_configs",
                "va_buffers",
            ):
                expected = 103 if name == "va_configs" else 102 if name == "hip_device" else 101
                self.assertEqual(final["counts"][name]["created"], expected, name)
                self.assertEqual(final["counts"][name]["released"], expected, name)
                self.assertEqual(final["counts"][name]["live"], 0, name)
                self.assertTrue(any(row["counts"][name]["live"] == 1 for row in rows), name)
            other = root / "libother.so"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-shared",
                    "-fPIC",
                    "-DSTUB_MARKER=29",
                    str(harness / "fixtures/resource_observer_stub.c"),
                    "-o",
                    str(other),
                ],
                check=True,
                capture_output=True,
            )
            binding = subprocess.run(
                [str(binary), str(stub), "bindings", str(other)],
                env=os.environ
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(binding.returncode, 0, binding.stderr)
            local_binary = root / "local-process"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    str(harness / "fixtures/resource_observer_local.c"),
                    "-ldl",
                    "-o",
                    str(local_binary),
                ],
                check=True,
                capture_output=True,
            )
            local = subprocess.run(
                [str(local_binary), str(stub)],
                env=os.environ
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(local.returncode, 0, local.stderr)
            local_counts = json.loads(output.read_text().splitlines()[-1])
            self.assertEqual(local_counts["counts"]["hip_device"]["created"], 1)
            self.assertEqual(local_counts["counts"]["hip_device"]["released"], 1)
            self.assertEqual(local_counts["binding_overflows"], 0)
            self.assertEqual(local_counts["resolution_failures"], 0)
            # Plain execution supplies the independent callback behavior oracle.
            subprocess.run(
                [str(local_binary), str(stub), str(other)], check=True, capture_output=True
            )
            callback = subprocess.run(
                [str(local_binary), str(stub), str(other)],
                env=os.environ
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(callback.returncode, 0, callback.stderr)
            callback_counts = json.loads(output.read_text().splitlines()[-1])
            self.assertEqual(callback_counts["resolution_failures"], 0)
            self.assertEqual(callback_counts["counts"]["hip_device"]["created"], 2)
            self.assertEqual(callback_counts["counts"]["hip_device"]["released"], 2)

            narrow = root / "hip-va-observer.so"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-shared",
                    "-fPIC",
                    "-DMAINSTREAM_PERF_NO_SURFACE=1",
                    str(harness / "resource_observer.c"),
                    "-ldl",
                    "-pthread",
                    "-o",
                    str(narrow),
                ],
                check=True,
                capture_output=True,
            )
            observed = subprocess.run(
                [str(binary), str(stub)],
                env=os.environ
                | {"LD_PRELOAD": str(narrow), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(observed.returncode, 0, observed.stderr)
            partial = json.loads(output.read_text().splitlines()[-1])
            self.assertIs(partial["surface_observation"], False)
            self.assertEqual(partial["counts"]["surfaces"]["created"], 0)
            self.assertEqual(partial["counts"]["hip_device"]["created"], 102)
            self.assertEqual(partial["counts"]["hip_device"]["released"], 102)
            self.assertEqual(partial["untracked_releases"], 0)

            self.assertEqual(final["counts"]["hip_device"]["units"], 0)
            self.assertEqual(final["counts"]["va_surfaces"]["created"], 404)
            self.assertEqual(final["counts"]["va_surfaces"]["released"], 404)
            self.assertEqual(final["counts"]["va_surfaces"]["live"], 0)
            self.assertTrue(any(row["counts"]["va_surfaces"]["live"] == 4 for row in rows))
            for mode in ("unknown", "overflow"):
                observed = subprocess.run(
                    [str(binary), str(stub), mode],
                    env=os.environ
                    | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                    capture_output=True,
                    text=True,
                    timeout=10,
                )
                self.assertEqual(observed.returncode, 0, observed.stderr)
                last = json.loads(output.read_text().splitlines()[-1])
                self.assertGreater(last["untracked_releases"], 0)
                self.assertEqual(last["overflows"], 0 if mode == "unknown" else 4464)
                self.assertTrue(all(c["live"] == 0 for c in last["counts"].values()))

    def test_surface_destroy_from_a_foreign_callback_is_forwarded(self):
        # NvBufSurfaceDestroy releases through the surface's own owner, so any
        # loaded definition forwards it. A GStreamer free callback tail-calls it
        # from GLib for imported surfaces and for the last of several references.
        if not shutil.which("cc"):
            self.skipTest("native C compiler required")
        harness = Path(__file__).parent
        fixtures = harness / "fixtures"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            observer, owner, glue, binary = (
                root / "observer.so",
                root / "libowner.so",
                root / "libglue.so",
                root / "process",
            )
            compile_flags = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
            for command in (
                compile_flags
                + ["-shared", "-fPIC", str(harness / "resource_observer.c"), "-ldl", "-pthread"]
                + ["-o", str(observer)],
                compile_flags
                + ["-shared", "-fPIC", str(fixtures / "resource_observer_owner_stub.c")]
                + ["-o", str(owner)],
                compile_flags
                + ["-shared", "-fPIC", str(fixtures / "resource_observer_glue.c")]
                + ["-o", str(glue)],
                compile_flags
                + [str(fixtures / "resource_observer_owner.c"), "-L" + str(root), "-lglue"]
                + ["-Wl,-rpath," + str(root), "-ldl", "-o", str(binary)],
            ):
                built = subprocess.run(command, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stderr)
            # Without the observer the fixture itself behaves.
            plain = subprocess.run(
                [str(binary), str(owner)], capture_output=True, text=True, timeout=10
            )
            self.assertEqual(plain.returncode, 0, plain.stdout + plain.stderr)
            output = root / "resources.jsonl"
            observed = subprocess.run(
                [str(binary), str(owner)],
                env=os.environ
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(observed.returncode, 0, observed.stderr)
            self.assertIn("destroy_calls=3 frees=2", observed.stdout)
            final = json.loads(output.read_text().splitlines()[-1])
            self.assertEqual(final["resolution_failures"], 0)
            self.assertEqual(final["counts"]["surfaces"]["created"], 1)
            self.assertEqual(final["counts"]["surfaces"]["released"], 1)


if __name__ == "__main__":
    unittest.main()
