# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the T3 linker oracle and the T4 boundary guard.

Derived from docs/research/TEST-ABI-SPEC.md (T3/T4 rows, section 2) and the
decision record docs/research/contracts/DECISION-ABI-ORACLE-BOUNDARY.md:

- The oracle compares every exported symbol in the ABI namespaces
  (nvds_, Nv[A-Z], gst_nv, provider_) with abi/<lib>.sym. gst_nvmessage_,
  gst_nvevent_ and gst_nvquery_ are ABI; mainstream_test_ counters are not.
- The boundary guard scans the native CMake tree (CMakeLists.txt and
  *.cmake), refuses to pass on zero scanned build files, and with
  --build-dir checks the generated link commands: a closed-set library may
  only be linked when it is built in that build tree.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
ORACLE = ROOT / "tools" / "linker-oracle.sh"
GUARD = ROOT / "tools" / "check-link-edges.py"
CLOSED = textwrap.dedent(
    """\
    ## NVIDIA-closed shared libraries

    | `libnvds_meta.so` | x |
    | `libnvdsgst_helper.so` | x |
    """
)


def run(cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


class LinkerOracleTests(unittest.TestCase):
    def setUp(self):
        for tool in ("cc", "ar", "nm"):
            if not shutil.which(tool):
                self.skipTest(tool + " unavailable")
        self.tmp = Path(tempfile.mkdtemp())
        (self.tmp / "abi").mkdir()
        (self.tmp / "build").mkdir()

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def lib(self, name, symbols, golden):
        src = self.tmp / (name + ".c")
        src.write_text("".join(f"int {s}(void) {{ return 0; }}\n" for s in symbols))
        obj = self.tmp / (name + ".o")
        self.assertEqual(run(["cc", "-c", str(src), "-o", str(obj)]).returncode, 0)
        archive = self.tmp / "build" / f"lib{name}.a"
        self.assertEqual(run(["ar", "rcs", str(archive), str(obj)]).returncode, 0)
        (self.tmp / "abi" / f"{name}.sym").write_text("".join(s + "\n" for s in sorted(golden)))

    def oracle(self):
        return run(["sh", str(ORACLE), "build"], cwd=self.tmp)

    def test_gst_nvmessage_event_query_exports_are_checked_against_the_golden(self):
        names = [
            "gst_nvmessage_is_stream_eos",
            "gst_nvevent_new_stream_eos",
            "gst_nvquery_batch_size_new",
            "nvds_bin_bus_handler",
        ]
        self.lib("helper", names, names)
        result = self.oracle()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("OK: helper (4 symbols)", result.stdout)

    def test_unlisted_gst_nv_export_is_an_abi_difference(self):
        self.lib("helper", ["gst_nvquery_extra_new", "nvds_x"], ["nvds_x"])
        result = self.oracle()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("gst_nvquery_extra_new", result.stdout)

    def test_unlisted_provider_export_is_an_abi_difference(self):
        self.lib("prov", ["provider_run", "provider_new_entry"], ["provider_run"])
        result = self.oracle()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("provider_new_entry", result.stdout)

    def test_test_counter_namespace_is_not_abi(self):
        self.lib("prov", ["provider_run", "mainstream_test_reads"], ["provider_run"])
        result = self.oracle()
        self.assertEqual(result.returncode, 0, result.stdout)


class BoundaryGuardTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.src = self.tmp / "src"
        (self.src / "libs" / "a").mkdir(parents=True)
        self.md = self.tmp / "CLOSED-SET.md"
        self.md.write_text(CLOSED)
        (self.src / "CMakeLists.txt").write_text("add_subdirectory(libs)\n")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def guard(self, *extra):
        return run([sys.executable, str(GUARD), str(self.src), str(self.md), *extra])

    def test_closed_library_linked_from_cmakelists_is_a_violation(self):
        (self.src / "libs" / "a" / "CMakeLists.txt").write_text(
            "target_link_libraries(a PRIVATE -lnvdsgst_helper)\n"
        )
        result = self.guard()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("libnvdsgst_helper.so", result.stdout)

    def test_closed_library_path_in_cmake_module_is_a_violation(self):
        (self.src / "libs" / "a" / "deps.cmake").write_text(
            "set(L /opt/nvidia/deepstream/deepstream/lib/libnvds_meta.so)\n"
        )
        result = self.guard()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)

    def test_replacement_target_and_comments_are_clean_and_counted(self):
        (self.src / "libs" / "a" / "CMakeLists.txt").write_text(
            "# replaces libnvds_meta.so (-lnvds_meta) with the clean-room target\n"
            "target_link_libraries(a PRIVATE nvds_meta)\n"
        )
        result = self.guard()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("2 build files scanned", result.stdout)

    def test_zero_scanned_build_files_refuses_to_pass(self):
        (self.src / "CMakeLists.txt").unlink()
        result = self.guard()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def build_dir(self, link_libraries, cache_dir=None):
        build = self.tmp / "build"
        build.mkdir()
        (build / "CMakeCache.txt").write_text(
            f"CMAKE_CACHEFILE_DIR:INTERNAL={cache_dir or build}\n"
        )
        (build / "build.ninja").write_text(
            "build libs/a/liba.so: C_SHARED_LIBRARY_LINKER__a_ obj.o\n"
            f"  LINK_LIBRARIES = {link_libraries}\n"
        )
        return build

    def test_generated_link_to_external_closed_library_is_a_violation(self):
        build = self.build_dir("/opt/nvidia/deepstream/deepstream/lib/libnvds_meta.so -lglib-2.0")
        result = self.guard("--build-dir", str(build))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("libnvds_meta.so", result.stdout)

    def test_generated_search_path_link_to_closed_library_is_a_violation(self):
        build = self.build_dir("-lnvdsgst_helper")
        result = self.guard("--build-dir", str(build))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)

    def test_source_built_replacement_in_the_build_tree_is_clean(self):
        build = self.build_dir(
            "libs/nvds_meta/libnvds_meta.a /in/container/build/libs/libnvdsgst_helper.so",
            cache_dir="/in/container/build",
        )
        result = self.guard("--build-dir", str(build))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("1 link commands checked", result.stdout)

    def test_makefile_generator_link_txt_is_checked(self):
        build = self.tmp / "build"
        link = build / "libs" / "CMakeFiles" / "a.dir"
        link.mkdir(parents=True)
        (build / "CMakeCache.txt").write_text(f"CMAKE_CACHEFILE_DIR:INTERNAL={build}\n")
        (link / "link.txt").write_text("/usr/bin/cc -shared -o liba.so a.o -lnvds_meta\n")
        result = self.guard("--build-dir", str(build))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)

    def test_build_dir_without_link_commands_refuses_to_pass(self):
        build = self.tmp / "build"
        build.mkdir()
        result = self.guard("--build-dir", str(build))
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)


class RepositoryGoldenTests(unittest.TestCase):
    """The checked-in goldens agree with the configured build (T3 on this tree)."""

    def test_linker_oracle_passes_on_this_build(self):
        build = os.environ.get("MAINSTREAM_BUILD_DIR")
        if not build:
            self.skipTest("MAINSTREAM_BUILD_DIR not set (CTest sets it)")
        result = run(["sh", str(ORACLE), build], cwd=ROOT)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_boundary_guard_passes_on_this_build(self):
        build = os.environ.get("MAINSTREAM_BUILD_DIR")
        if not build:
            self.skipTest("MAINSTREAM_BUILD_DIR not set (CTest sets it)")
        result = run(
            [
                sys.executable,
                str(GUARD),
                str(ROOT / "src"),
                str(ROOT / "docs" / "audit" / "CLOSED-SET.md"),
                "--build-dir",
                build,
            ]
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
