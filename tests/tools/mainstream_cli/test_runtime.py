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
