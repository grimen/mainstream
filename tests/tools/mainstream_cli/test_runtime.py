#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build-environment contract from docs/devshell-rocm.md."""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.runtime import (  # noqa: E402
    Runtime,
    build_runtime,
    resolve_runtime,
    source_root,
)
from mainstream_cli.util import CommandResult  # noqa: E402


class RuntimeBuildContractTest(unittest.TestCase):
    def test_rocm_build_uses_documented_host_include_library_and_cmake_root(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "src").mkdir()
            (root / "src" / "CMakeLists.txt").write_text("project(test)\n")
            app = root / "build" / "apps" / "mainstream-app" / "deepstream-app"
            app.parent.mkdir(parents=True)
            app.write_text("")
            app.chmod(0o755)
            plugins = root / "build" / "gst-plugins"
            plugins.mkdir()
            runtime = Runtime(root, root / "build", app, plugins)
            calls = []

            def successful(args, **kwargs):
                calls.append((list(map(str, args)), kwargs))
                return CommandResult(list(map(str, args)), 0, "", "")

            with (
                patch.dict(os.environ, {}, clear=True),
                patch("mainstream_cli.runtime.rocm_root", return_value=Path("/opt/rocm")),
                patch("mainstream_cli.runtime.run_command", side_effect=successful),
            ):
                build_runtime(runtime, jobs=1)

            configure, configure_kwargs = calls[0]
            env = configure_kwargs["env"]
            self.assertIn("-DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm", configure)
            self.assertEqual(env["CPATH"], "/opt/rocm/include")
            self.assertEqual(env["LIBRARY_PATH"], "/opt/rocm/lib")
            self.assertEqual(env["LD_LIBRARY_PATH"], "/opt/rocm/lib")
            self.assertNotIn("/usr/lib", env["LD_LIBRARY_PATH"].split(":")[0])

            with (
                patch.dict(os.environ, {"CPATH": "/custom/include"}),
                patch("mainstream_cli.runtime.rocm_root", return_value=Path("/opt/rocm")),
                patch("mainstream_cli.runtime.run_command", side_effect=successful),
            ):
                build_runtime(runtime, jobs=1)
            env = calls[-1][1]["env"]
            self.assertEqual(env["CPATH"], "/opt/rocm/include:/custom/include")

    def test_runtime_build_skips_the_test_tree(self) -> None:
        # The runtime needs plugins and deepstream-app only. The test tree
        # needs extra submodules a fresh checkout does not have.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = root / "build" / "apps" / "mainstream-app" / "deepstream-app"
            app.parent.mkdir(parents=True)
            app.write_text("")
            app.chmod(0o755)
            plugins = root / "build" / "gst-plugins"
            plugins.mkdir()
            runtime = Runtime(root, root / "build", app, plugins)
            calls = []

            def successful(args, **kwargs):
                calls.append(list(map(str, args)))
                return CommandResult(list(map(str, args)), 0, "", "")

            with (
                patch("mainstream_cli.runtime.rocm_root", return_value=None),
                patch("mainstream_cli.runtime.run_command", side_effect=successful),
            ):
                build_runtime(runtime, jobs=1)
            self.assertIn("-DMAINSTREAM_BUILD_TESTS=OFF", calls[0])

            # An existing tree (for example from `just build`) keeps its test tree.
            (root / "build" / "CMakeCache.txt").write_text("")
            calls.clear()
            with (
                patch("mainstream_cli.runtime.rocm_root", return_value=None),
                patch("mainstream_cli.runtime.run_command", side_effect=successful),
            ):
                build_runtime(runtime, jobs=1)
            self.assertFalse(any("MAINSTREAM_BUILD_TESTS" in arg for arg in calls[0]))

    def test_environment_keeps_model_cache_and_plugin_registry_in_the_build(self) -> None:
        # MIGraphX recompiles every run without MAINSTREAM_MXR_CACHE, and a
        # stale ~/.cache GStreamer registry can hide installed elements.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = Runtime(root, root / "build", root / "app", root / "build" / "gst-plugins")
            with patch.dict(os.environ, {}, clear=True):
                env = runtime.environment()
            self.assertEqual(env["MAINSTREAM_MXR_CACHE"], str(root / "build" / "mxr-cache"))
            self.assertTrue((root / "build" / "mxr-cache").is_dir())
            self.assertEqual(env["GST_REGISTRY"], str(root / "build" / "gst-registry.bin"))
            with patch.dict(
                os.environ,
                {"MAINSTREAM_MXR_CACHE": "/cache", "GST_REGISTRY": "/reg.bin"},
                clear=True,
            ):
                env = runtime.environment()
            self.assertEqual(env["MAINSTREAM_MXR_CACHE"], "/cache")
            self.assertEqual(env["GST_REGISTRY"], "/reg.bin")

    def test_environment_falls_back_when_build_and_home_are_read_only(self) -> None:
        # An installed runtime owned by root, run with HOME=/ (container -u 1000).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = Runtime(root, root / "ro-build", root / "app", root / "plugins")
            real_access = os.access

            def access(path, mode):
                if str(path).startswith((str(root / "ro-build"), str(root / "home"))):
                    return False
                return real_access(path, mode)

            with (
                patch.dict(os.environ, {}, clear=True),
                patch("mainstream_cli.runtime.os.access", side_effect=access),
                patch("mainstream_cli.runtime.Path.home", return_value=root / "home"),
                patch("mainstream_cli.runtime.tempfile.gettempdir", return_value=str(root / "tmp")),
            ):
                env = runtime.environment()
            self.assertTrue(env["MAINSTREAM_MXR_CACHE"].startswith(str(root / "tmp")))

    def test_installed_container_runtime_layout(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = root / "bin" / "deepstream-app"
            app.parent.mkdir()
            app.write_text("")
            app.chmod(0o755)
            plugins = root / "lib" / "gst-plugins"
            plugins.mkdir(parents=True)
            runtime = resolve_runtime(str(root), require_built=True)
            self.assertEqual(runtime.app, app)
            self.assertEqual(runtime.plugins, plugins)
            self.assertTrue(runtime.built)

    def test_source_checkout_discovery_does_not_depend_on_cwd(self) -> None:
        with patch("mainstream_cli.runtime.Path.cwd", return_value=Path("/")):
            self.assertEqual(source_root(), REPO)


if __name__ == "__main__":
    unittest.main()
