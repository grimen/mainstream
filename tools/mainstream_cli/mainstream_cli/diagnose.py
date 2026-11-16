# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import json
import platform
import shutil
import zipfile
from pathlib import Path

from .framework import compatibility, detect_project
from .migrate import analyze_config
from .project import Project
from .runtime import Runtime, migraphx_library
from .util import redact_text, run_command


def check(
    checks: list[dict[str, str]],
    identifier: str,
    status: str,
    message: str,
    remedy: str = "",
) -> None:
    checks.append({"id": identifier, "status": status, "message": message, "remedy": remedy})


def _command_check(checks: list[dict[str, str]], command: str, remedy: str) -> None:
    path = shutil.which(command)
    check(
        checks,
        f"command.{command}",
        "pass" if path else "fail",
        f"{command}: {path or 'not found'}",
        "" if path else remedy,
    )


def diagnose(runtime: Runtime, project: Project | None = None) -> tuple[dict[str, object], int]:
    checks: list[dict[str, str]] = []
    check(checks, "host.platform", "pass", f"{platform.platform()} ({platform.machine()})")
    for command in ("python3", "cmake", "pkg-config", "gst-inspect-1.0"):
        _command_check(
            checks,
            command,
            "Run `mainstream setup --install-deps` or install the host build/GStreamer dependencies.",
        )
    check(
        checks,
        "runtime.build",
        "pass" if runtime.built else "fail",
        f"deepstream-app: {runtime.app}; plugins: {runtime.plugins}",
        "" if runtime.built else f"Run `mainstream setup --runtime {runtime.root}`.",
    )
    if runtime.built:
        elements = ["nvvideoconvert", "nvstreammux", "nvdsosd", "nvurisrcbin"]
        if project and project.template == "detect":
            elements.append("nvinfer")
        for element in elements:
            result = runtime.inspect(element)
            check(
                checks,
                f"runtime.element.{element}",
                "pass" if result.returncode == 0 else "fail",
                f"{element}: {'available' if result.returncode == 0 else result.output.strip()[-500:]}",
                ""
                if result.returncode == 0
                else "Rebuild the runtime and check GST_PLUGIN_PATH/library loading.",
            )
    detection = project is not None and project.template == "detect"
    kfd = Path("/dev/kfd").exists()
    check(
        checks,
        "gpu.kfd",
        "pass" if kfd else ("fail" if detection else "warn"),
        "/dev/kfd is present" if kfd else "/dev/kfd not found; CPU video demo remains available",
        "" if kfd else "For real AMD inference, expose the AMD compute device and ROCm userspace.",
    )
    renders = sorted(Path("/dev/dri").glob("renderD*"))
    check(
        checks,
        "gpu.render",
        "pass" if renders else "warn",
        "Render nodes: " + (", ".join(str(path) for path in renders) if renders else "none found"),
        ""
        if renders
        else "For VA-API acceleration, expose /dev/dri/renderD* and install a VA driver.",
    )
    mgx = migraphx_library()
    check(
        checks,
        "gpu.migraphx",
        "pass" if mgx else ("fail" if detection else "warn"),
        f"MIGraphX C library: {mgx or 'not found'}",
        ""
        if mgx
        else "Install ROCm MIGraphX for real detection, or use the video template without inference.",
    )
    if kfd and shutil.which("rocminfo"):
        result = run_command(["rocminfo"], timeout=20)
        check(
            checks,
            "gpu.rocminfo",
            "pass" if result.returncode == 0 else "fail",
            "rocminfo succeeded" if result.returncode == 0 else result.output.strip()[-1000:],
            ""
            if result.returncode == 0
            else "Check ROCm installation, device permissions, and host/sandbox device access.",
        )
    if project:
        check(checks, "project.config", "pass", f"{project.template}: {project.config}")
        try:
            detection = detect_project(project.root, config=str(project.config))
            if project.template not in ("detect", "video"):
                check(
                    checks,
                    "project.framework",
                    "pass" if detection.framework in ("deepstream", "savant") else "warn",
                    f"{detection.framework} ({detection.confidence} confidence)",
                    "Select the intended framework and entry point during migration."
                    if detection.framework in ("mixed", "unknown")
                    else "",
                )
                version_status = compatibility(detection)
                check(
                    checks,
                    "project.deepstream-version",
                    "pass"
                    if version_status == "supported"
                    else "fail"
                    if version_status == "unsupported"
                    else "warn",
                    f"source={detection.deepstream_version or 'unknown'}, target=9.1, status={version_status}",
                    "Upgrade the application to DeepStream 9.1."
                    if version_status == "unsupported"
                    else "Assert a verified version or treat execution as experimental."
                    if version_status == "unverified"
                    else "",
                )
            if detection.framework == "savant":
                check(
                    checks,
                    "project.savant-execution",
                    "warn",
                    "Savant adoption is detected, but automated execution/validation is not implemented.",
                    f"Use the documented Savant environment with `python -m savant.entrypoint {project.config}`.",
                )
            else:
                findings = analyze_config(project.config)
                for index, item in enumerate(findings):
                    if item["kind"] in ("config-found", "yaml-manual"):
                        continue
                    status = item["status"]
                    mapped = "pass" if status == "supported" else "warn"
                    if status in ("manual", "missing"):
                        mapped = "fail"
                    if status == "missing" and project.template == "detect":
                        mapped = "warn"
                    check(
                        checks,
                        f"project.finding.{index}.{item['kind']}",
                        mapped,
                        f"{item['message']} ({item['file']})",
                        item["remedy"],
                    )
        except Exception as exc:
            check(
                checks,
                "project.parse",
                "fail",
                str(exc),
                "Correct the config or run mainstream migrate.",
            )
    failures = sum(item["status"] == "fail" for item in checks)
    warnings = sum(item["status"] == "warn" for item in checks)
    report = {
        "schema": "mainstream.diagnose.v1",
        "ok": failures == 0,
        "project": str(project.root) if project else None,
        "runtime": str(runtime.root),
        "checks": checks,
        "summary": {"failures": failures, "warnings": warnings},
    }
    return report, 0 if failures == 0 else 1


def render_report(report: dict[str, object]) -> str:
    lines = []
    for item in report["checks"]:
        label = {"pass": "OK", "warn": "WARN", "fail": "FAIL"}[item["status"]]
        lines.append(f"{label:4} {item['id']}: {redact_text(item['message'])}")
        if item["status"] != "pass" and item["remedy"]:
            lines.append(f"     → {redact_text(item['remedy'])}")
    summary = report["summary"]
    lines.append(f"Diagnosis: {summary['failures']} failure(s), {summary['warnings']} warning(s)")
    return "\n".join(lines) + "\n"


def _redacted(value):
    if isinstance(value, dict):
        return {key: _redacted(item) for key, item in value.items()}
    if isinstance(value, list):
        return [_redacted(item) for item in value]
    if isinstance(value, str):
        return redact_text(value)
    return value


def write_bundle(path: Path, report: dict[str, object]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    serialized = json.dumps(_redacted(report), indent=2, sort_keys=True)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as bundle:
        bundle.writestr("diagnose.json", serialized + "\n")
        bundle.writestr("diagnose.txt", render_report(report))
        bundle.writestr(
            "README.txt",
            "Mainstream diagnostic report. Secrets and URI credentials are redacted. "
            "No project sources, models, shell history, or arbitrary environment values are included.\n",
        )
