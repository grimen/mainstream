# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import ctypes.util
import os
import shutil
import tempfile
from dataclasses import dataclass
from pathlib import Path

from .util import CliError, run_command


@dataclass(frozen=True)
class Runtime:
    root: Path
    build: Path
    app: Path
    plugins: Path

    @property
    def built(self) -> bool:
        return self.app.is_file() and os.access(self.app, os.X_OK) and self.plugins.is_dir()

    def environment(self) -> dict[str, str]:
        env = os.environ.copy()
        existing = env.get("GST_PLUGIN_PATH", "")
        paths = [str(self.plugins)]
        if existing:
            paths.append(existing)
        env["GST_PLUGIN_PATH"] = os.pathsep.join(paths)
        env.setdefault("GST_PLUGIN_DIR", str(self.plugins))
        state = self._state_dir()
        # Without a cache MIGraphX recompiles the model on every run.
        if "MAINSTREAM_MXR_CACHE" not in env:
            cache = state / "mxr-cache"
            cache.mkdir(parents=True, exist_ok=True)
            env["MAINSTREAM_MXR_CACHE"] = str(cache)
        # A stale or partial ~/.cache GStreamer registry can hide installed
        # elements such as h264parse; keep one next to the runtime instead.
        env.setdefault("GST_REGISTRY", str(state / "gst-registry.bin"))
        return env

    def _state_dir(self) -> Path:
        """Writable place for caches: the build tree, else ~/.cache/mainstream."""
        try:
            self.build.mkdir(parents=True, exist_ok=True)
            if os.access(self.build, os.W_OK):
                return self.build
        except OSError:
            pass
        for fallback in (
            Path.home() / ".cache" / "mainstream",
            Path(tempfile.gettempdir()) / f"mainstream-{os.getuid()}",
        ):
            try:
                fallback.mkdir(parents=True, exist_ok=True)
                if os.access(fallback, os.W_OK):
                    return fallback
            except OSError:
                continue
        raise CliError("No writable directory for the model cache; set MAINSTREAM_MXR_CACHE.")

    def inspect(self, element: str, timeout: int = 20):
        return run_command(["gst-inspect-1.0", element], env=self.environment(), timeout=timeout)

    def revision(self) -> str | None:
        result = run_command(["git", "-C", self.root, "rev-parse", "HEAD"], timeout=10)
        return result.stdout.strip() if result.returncode == 0 else None


def source_root() -> Path | None:
    candidate = Path(__file__).resolve().parents[3]
    if (candidate / "src" / "CMakeLists.txt").is_file():
        return candidate
    cwd = Path.cwd()
    if (cwd / "src" / "CMakeLists.txt").is_file():
        return cwd
    return None


def resolve_runtime(explicit: str | None = None, *, require_built: bool = False) -> Runtime:
    value = explicit or os.environ.get("MAINSTREAM_ROOT")
    root = Path(value).expanduser().resolve() if value else source_root()
    if root is None:
        raise CliError(
            "Cannot find a Mainstream source checkout. Pass --runtime ROOT or set MAINSTREAM_ROOT."
        )
    installed_app = root / "bin" / "deepstream-app"
    installed_plugins = root / "lib" / "gst-plugins"
    if installed_app.is_file() and installed_plugins.is_dir():
        build = root
        app = installed_app
        plugins = installed_plugins
    else:
        build = root / "build"
        app_candidates = [
            build / "apps" / "mainstream-app" / "deepstream-app",
            build / "deepstream-app",
            build / "src" / "apps" / "mainstream-app" / "deepstream-app",
        ]
        app = next((path for path in app_candidates if path.is_file()), app_candidates[0])
        plugins = build / "gst-plugins"
    runtime = Runtime(root, build, app, plugins)
    if require_built and not runtime.built:
        raise CliError(
            f"Mainstream runtime is not built at {build}. Run `mainstream setup --runtime {root}`."
        )
    return runtime


def rocm_root() -> Path | None:
    root = Path(os.environ.get("ROCM_PATH", "/opt/rocm"))
    return root if root.is_dir() else None


def build_runtime(runtime: Runtime, jobs: int | None = None) -> None:
    if not shutil.which("cmake"):
        raise CliError("cmake is required. Run `mainstream diagnose` for dependency details.")
    env = os.environ.copy()
    configure_args = [
        "cmake",
        "-B",
        runtime.build,
        "-S",
        runtime.root / "src",
        "-DCMAKE_BUILD_TYPE=Debug",
    ]
    # The runtime needs the plugins and deepstream-app only; the test tree
    # needs submodules a fresh checkout does not have. Only a new build tree
    # gets this: an existing one keeps its choice (`just build` turns it on).
    if not (Path(runtime.build) / "CMakeCache.txt").exists():
        configure_args.append("-DMAINSTREAM_BUILD_TESTS=OFF")
    rocm = rocm_root()
    if rocm:
        for name, value in (
            ("CPATH", rocm / "include"),
            ("LIBRARY_PATH", rocm / "lib"),
            ("LD_LIBRARY_PATH", rocm / "lib"),
        ):
            current = env.get(name)
            env[name] = os.pathsep.join((str(value), current)) if current else str(value)
        configure_args.append(f"-DCMAKE_HIP_COMPILER_ROCM_ROOT={rocm}")
    configure = run_command(configure_args, cwd=runtime.root, env=env, timeout=300)
    if configure.returncode != 0:
        raise CliError("CMake configure failed:\n" + configure.output[-6000:])
    if jobs is None:
        jobs = 1 if Path("/dev/kfd").exists() else min(os.cpu_count() or 2, 16)
    build = run_command(
        ["cmake", "--build", runtime.build, "-j", str(jobs)],
        cwd=runtime.root,
        env=env,
        timeout=1800,
    )
    if build.returncode != 0:
        raise CliError("Runtime build failed:\n" + build.output[-6000:])
    if not runtime.built:
        raise CliError(f"Build completed but {runtime.app} or {runtime.plugins} is missing.")


def migraphx_library() -> str | None:
    for path in (
        os.environ.get("MIGRAPHX_LIB"),
        "/opt/rocm/lib/libmigraphx_c.so",
        "/opt/rocm/lib/libmigraphx_c.so.3",
        "/usr/lib/libmigraphx_c.so",
    ):
        if path and Path(path).is_file():
            return path
    return ctypes.util.find_library("migraphx_c")
