# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import argparse
import os
import re
import sys
import tempfile
from pathlib import Path

from . import __version__
from .benchmark import run_benchmark
from .diagnose import diagnose, render_report, write_bundle
from .framework import compatibility, compatibility_allowed, detect_project
from .media import prepare_assets
from .migrate import migrate_project
from .project import Project, create_project, load_project
from .runtime import Runtime, build_runtime, migraphx_library, resolve_runtime
from .util import CliError, print_json, result_payload, run_command


def _runtime(args: argparse.Namespace, require_built: bool = False):
    return resolve_runtime(getattr(args, "runtime", None), require_built=require_built)


def _create(args: argparse.Namespace) -> int:
    project = create_project(args.path, args.template, args.source)
    result = result_payload(
        "create",
        True,
        project=str(project.root),
        template=project.template,
        config=str(project.config),
    )
    if args.json:
        print_json(result)
    else:
        print(f"Created {project.template} project: {project.root}")
        if project.template == "video":
            print("This is a CPU runtime demo — no inference.")
        print(f"Next: mainstream run {project.root}")
    return 0


def _setup(args: argparse.Namespace) -> int:
    runtime = _runtime(args)
    if args.install_deps:
        script = runtime.root / "scripts" / "install-cpu-deps.sh"
        result = run_command([script], cwd=runtime.root, env=runtime.environment(), timeout=1800)
        if result.returncode != 0:
            raise CliError("Dependency installation failed:\n" + result.output[-6000:])
    else:
        result = run_command(
            [runtime.root / "scripts" / "install-cpu-deps.sh", "--check"],
            cwd=runtime.root,
            env=runtime.environment(),
            timeout=120,
        )
        if result.returncode != 0 and not runtime.built:
            raise CliError(
                "Dependency check failed. Install explicitly with `mainstream setup --install-deps`.\n"
                + result.output[-6000:]
            )
    if not runtime.built or args.force_build:
        print("Building the Mainstream runtime...")
        build_runtime(runtime, args.jobs)
    print(f"Mainstream runtime ready: {runtime.app}")
    return 0


def _modified_config(project: Project, source: str | None, headless: bool) -> Path | None:
    if not source and not headless:
        return None
    fd, temporary = tempfile.mkstemp(
        prefix=".mainstream-run-", suffix=project.config.suffix, dir=project.config.parent
    )
    os.close(fd)
    target = Path(temporary)
    if project.config.suffix.lower() in (".yml", ".yaml"):
        content = project.config.read_text()
        if source:
            if re.search(r"^\s+(?:uri|location)\s*:", content, re.M):
                content = re.sub(
                    r"^(\s+)(uri|location)\s*:.*$",
                    rf"\g<1>\g<2>: {source}",
                    content,
                    count=1,
                    flags=re.M,
                )
            else:
                content += f"\nsource0:\n  enable: 1\n  type: 2\n  uri: {source}\n"
        if headless:
            yaml_lines = content.splitlines()
            group = None
            for index, line in enumerate(yaml_lines):
                match = re.match(r"^([A-Za-z][A-Za-z0-9_-]*):", line)
                if match:
                    group = match.group(1)
                if group and re.fullmatch(r"sink\d*", group):
                    if re.match(r"^\s+type\s*:", line):
                        yaml_lines[index] = re.sub(r"type\s*:.*$", "type: 1", line)
                    elif re.match(r"^\s+sync\s*:", line):
                        yaml_lines[index] = re.sub(r"sync\s*:.*$", "sync: false", line)
            content = "\n".join(yaml_lines) + "\n"
        target.write_text(content)
        return target
    lines = project.config.read_text().splitlines()
    group = None
    source_done = not source
    for index, line in enumerate(lines):
        match = re.match(r"^\[([^]]+)]", line)
        if match:
            group = match.group(1)
        if source and group and re.fullmatch(r"source\d*", group) and line.startswith("uri="):
            lines[index] = f"uri={source}"
            source_done = True
        if headless and group and re.fullmatch(r"sink\d*", group):
            if line.startswith("type="):
                lines[index] = "type=1"
            elif line.startswith("sync="):
                lines[index] = "sync=0"
    if not source_done:
        lines.extend(["", "[source0]", "enable=1", "type=2", f"uri={source}"])
    target.write_text("\n".join(lines) + "\n")
    return target


def _execute_run(
    project: Project,
    runtime: Runtime,
    config: Path,
    show_output: bool,
    expect_file: bool = True,
    require_detections: bool = True,
) -> dict[str, object]:
    before = {}
    if project.template == "detect":
        before = {
            path: path.stat().st_mtime_ns
            for path in (project.root / "kitti").glob("*.txt")
            if path.is_file()
        }
    env = runtime.environment()
    env["GST_DEBUG_NO_COLOR"] = "1"
    if project.template == "detect":
        env["GST_DEBUG"] = "nvinfer:3"
    timeout = 900 if project.template == "detect" else 180
    result = run_command([runtime.app, "-c", config], cwd=config.parent, env=env, timeout=timeout)
    if show_output and result.output:
        print(result.output, end="" if result.output.endswith("\n") else "\n")
    if result.returncode != 0 or "App run successful" not in result.output:
        raise CliError(f"Pipeline failed (exit {result.returncode}):\n{result.output[-6000:]}")
    output = project.root / "output.mp4"
    if project.template in ("detect", "video") and expect_file:
        if not output.is_file() or output.stat().st_size == 0:
            raise CliError(f"Pipeline reached EOS but did not produce a non-empty {output}.")
    if project.template == "detect":
        if "dummy passthrough" in result.output:
            raise CliError(
                "Detection used dummy inference; this is not a successful detection demo."
            )
        detections = []
        for path in (project.root / "kitti").glob("*.txt"):
            if (
                path.is_file()
                and path.stat().st_size > 0
                and before.get(path) != path.stat().st_mtime_ns
            ):
                detections.append(path)
        if require_detections and not detections:
            raise CliError(
                "Real inference completed but no objects were written. Check the model, source, and nvinfer logs."
            )
        return {
            "detections": len(detections),
            "output": str(output) if expect_file else "fake sink",
        }
    if project.template == "external":
        return {"output": "deepstream-app completed"}
    return {"output": str(output) if expect_file else "fake sink"}


def _guard_execution(args: argparse.Namespace, project: Project) -> None:
    if project.template in ("detect", "video"):
        return
    detection = detect_project(
        project.root,
        framework=getattr(args, "framework", None),
        ds_version=getattr(args, "ds_version", None),
        config=args.config,
    )
    if detection.framework == "savant":
        config = detection.entrypoint or project.config
        raise CliError(
            "Savant execution is not automated yet. Use the documented Savant environment and "
            f"`python -m savant.entrypoint {config}` after reviewing `mainstream migrate {project.root}`.",
            3,
        )
    if detection.framework == "mixed":
        raise CliError(
            "Both DeepStream and Savant entry points were detected. Select one with --framework and --config.",
            3,
        )
    status = compatibility(detection)
    if not compatibility_allowed(detection, getattr(args, "allow_unverified", False)):
        if status == "unsupported":
            message = (
                f"DeepStream {detection.deepstream_version} is unsupported; Mainstream targets 9.1."
            )
        else:
            message = (
                f"DeepStream version is {detection.deepstream_version or 'unknown'} and unverified. "
                "Use --ds-version 9.1 with positive evidence or --allow-unverified to experiment."
            )
        raise CliError(message, 3)


def _run(args: argparse.Namespace) -> int:
    project = load_project(args.path, args.config)
    _guard_execution(args, project)
    runtime = _runtime(args, require_built=True)
    if not args.json and project.template in ("detect", "video"):
        print("Preparing demo assets (existing verified assets are reused)...")
    prepare_assets(project, runtime)
    temporary = _modified_config(project, args.source, args.headless)
    try:
        details = _execute_run(
            project,
            runtime,
            temporary or project.config,
            not args.json,
            not args.headless,
            args.source is None,
        )
    finally:
        if temporary:
            temporary.unlink(missing_ok=True)
    if args.json:
        print_json(result_payload("run", True, project=str(project.root), **details))
    else:
        print(f"Run successful. Output: {details['output']}")
        if project.template == "detect":
            print(f"Detection frames with objects: {details['detections']}")
    return 0


def _migrate(args: argparse.Namespace) -> int:
    report, code = migrate_project(
        args.path,
        config=args.config,
        apply=args.apply,
        sample_root=args.sample_root,
        framework=args.framework,
        ds_version=args.ds_version,
        allow_unverified=args.allow_unverified,
    )
    if args.json:
        print_json(report)
    else:
        for item in report["findings"]:
            print(f"{item['status'].upper():12} {item['kind']}: {item['message']}")
            if item["status"] != "supported":
                print(f"             → {item['remedy']}")
        print(f"Migration: {'blocked' if report['blocked'] else 'ready'}; applied={args.apply}")
    return code


def _diagnose(args: argparse.Namespace) -> int:
    runtime = _runtime(args)
    project = load_project(args.path, args.config) if args.path or args.config else None
    report, code = diagnose(runtime, project)
    if args.bundle:
        write_bundle(args.bundle, report)
    if args.json:
        print_json(report)
    else:
        print(render_report(report), end="")
        if args.bundle:
            print(f"Support bundle: {args.bundle}")
    return code


def _benchmark(args: argparse.Namespace) -> int:
    project = load_project(args.path, args.config)
    _guard_execution(args, project)
    runtime = _runtime(args, require_built=True)
    if not args.json and project.template in ("detect", "video"):
        print("Preparing demo assets before benchmarking...")
    prepare_assets(project, runtime)
    if not args.json:
        print(f"Measuring pipeline FPS for {3 if args.release else args.runs} run(s)...")
    report = run_benchmark(
        project,
        runtime,
        duration=args.duration,
        warmup=args.warmup,
        runs=args.runs,
        interval=args.interval,
        output=args.output,
        release=args.release,
    )
    if args.json:
        print_json(report)
    else:
        print(
            f"{report['methodology']} pipeline benchmark: {report['aggregate_fps']:.2f} FPS "
            f"across {report['runs']} run(s); sink=fakesink"
        )
        print(f"Report: {report['output']}")
    return 0


def _quickstart(args: argparse.Namespace) -> int:
    if not args.yes:
        if not sys.stdin.isatty():
            raise CliError("Non-interactive quickstart requires --yes.", 2)
        response = input(
            "Build missing runtime assets and download demo assets when needed? [y/N] "
        )
        if response.lower() not in ("y", "yes"):
            print("Quickstart cancelled.")
            return 1
    runtime = _runtime(args)
    if not runtime.built:
        if not args.json:
            print("Building the Mainstream runtime (this can take a while)...")
        build_runtime(runtime, args.jobs)
    template = args.template
    if template == "auto":
        template = "detect" if Path("/dev/kfd").exists() and migraphx_library() else "video"
    path = args.path.expanduser().resolve()
    project = (
        load_project(path)
        if (path / "mainstream.toml").is_file()
        else create_project(path, template, args.source)
    )
    if project.template != template and args.template != "auto":
        raise CliError(f"Existing project uses {project.template}, not requested {template}.")
    if not args.json:
        label = (
            "real YOLO/MIGraphX inference"
            if project.template == "detect"
            else "CPU runtime demo — no inference"
        )
        print(f"Quickstart: {label}")
    prepare_assets(project, runtime)
    details = _execute_run(project, runtime, project.config, not args.json)
    if args.json:
        print_json(
            result_payload(
                "quickstart", True, project=str(project.root), template=project.template, **details
            )
        )
    else:
        print(f"Quickstart successful: {project.root}")
        print(f"Next: mainstream diagnose {project.root}")
        print(f"Then: mainstream benchmark {project.root}")
    return 0


def _runtime_option(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--runtime", default=argparse.SUPPRESS, help="Mainstream source checkout")


def _framework_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--framework", choices=("deepstream", "savant"))
    parser.add_argument("--ds-version", help="Assert the source DeepStream MAJOR.MINOR version")
    parser.add_argument(
        "--allow-unverified",
        action="store_true",
        help="Allow unknown/newer versions without claiming compatibility",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="mainstream",
        description="Create, migrate, diagnose, run, and benchmark Mainstream/DeepStream projects.",
    )
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    parser.add_argument("--json", action="store_true", help="Emit structured JSON")
    parser.add_argument("--runtime", help="Mainstream source checkout")
    parser.add_argument("--verbose", action="store_true", help="Include command output on failures")
    sub = parser.add_subparsers(dest="command", required=True)

    create = sub.add_parser("create", help="Create a greenfield project")
    create.add_argument("path", type=Path)
    create.add_argument("--template", choices=("detect", "video"), default="detect")
    create.add_argument("--source")
    _runtime_option(create)
    create.set_defaults(handler=_create)

    setup = sub.add_parser("setup", help="Check dependencies and build the runtime")
    setup.add_argument("--install-deps", action="store_true")
    setup.add_argument("--force-build", action="store_true")
    setup.add_argument("--jobs", type=int)
    _runtime_option(setup)
    setup.set_defaults(handler=_setup)

    quickstart = sub.add_parser("quickstart", help="Create and run a first project")
    quickstart.add_argument("path", nargs="?", type=Path, default=Path("mainstream-demo"))
    quickstart.add_argument("--template", choices=("auto", "detect", "video"), default="auto")
    quickstart.add_argument("--source")
    quickstart.add_argument("--yes", action="store_true")
    quickstart.add_argument("--jobs", type=int)
    _runtime_option(quickstart)
    quickstart.set_defaults(handler=_quickstart)

    run = sub.add_parser("run", help="Run a Mainstream or DeepStream config")
    run.add_argument("path", nargs="?", type=Path, default=Path("."))
    run.add_argument("--config")
    run.add_argument("--source")
    run.add_argument("--headless", action="store_true")
    _framework_options(run)
    _runtime_option(run)
    run.set_defaults(handler=_run)

    migrate = sub.add_parser(
        "migrate", help="Assess and conservatively adopt DeepStream or Savant projects"
    )
    migrate.add_argument("path", nargs="?", type=Path, default=Path("."))
    migrate.add_argument("--config")
    migrate.add_argument("--apply", action="store_true")
    migrate.add_argument("--sample-root")
    _framework_options(migrate)
    _runtime_option(migrate)
    migrate.set_defaults(handler=_migrate)

    for name in ("diagnose", "doctor"):
        doctor = sub.add_parser(name, help="Diagnose host, runtime, and project health")
        doctor.add_argument("path", nargs="?", type=Path)
        doctor.add_argument("--config")
        doctor.add_argument("--bundle", type=Path)
        _runtime_option(doctor)
        doctor.set_defaults(handler=_diagnose)

    benchmark = sub.add_parser("benchmark", help="Measure end-to-end pipeline FPS")
    benchmark.add_argument("path", nargs="?", type=Path, default=Path("."))
    benchmark.add_argument("--config")
    benchmark.add_argument("--duration", type=int, default=30)
    benchmark.add_argument("--warmup", type=int, default=5)
    benchmark.add_argument("--runs", type=int, default=1)
    benchmark.add_argument("--interval", type=int, default=1)
    benchmark.add_argument("--output", type=Path)
    benchmark.add_argument("--release", action="store_true")
    _framework_options(benchmark)
    _runtime_option(benchmark)
    benchmark.set_defaults(handler=_benchmark)
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except CliError as exc:
        if args.json:
            print_json(result_payload(args.command, False, error=str(exc)))
        else:
            print(f"mainstream: {exc}", file=sys.stderr)
        return exc.code
    except KeyboardInterrupt:
        print("mainstream: interrupted", file=sys.stderr)
        return 130
