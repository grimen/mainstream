#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #759. The eight app trees match the NVIDIA sources again.

The check reads the files. A tree that still contains a Mainstream edit fails.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

MARKER = "ISSUE_759_NVIDIA_SOURCES"

# Directory names from the issue, under src/apps.
TREES = (
    "sample_apps/deepstream-appsrc-cuda-test",
    "sample_apps/deepstream-image-decode-test",
    "sample_apps/deepstream-3d-action-recognition",
    "sample_apps/deepstream-dewarper-test",
    "sample_apps/deepstream-ipc-test",
    "reference_apps/deepstream-ipc-test-sr",
    "reference_apps/deepstream-bodypose-3d",
    "sample_apps/deepstream-nvdsanalytics-test",
)

SOURCE_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".cc"}
# includes/nvdsmeta_schema.h already typedefs NvDsJoint. The NVIDIA payload
# file typedefs the same name, so that one file keeps the open-schema names.
PAYLOAD = (
    "src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream-sdk/eventmsg_payload.cpp"
)


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def read(root: Path, rel: str) -> str:
    path = root / rel
    if not path.is_file():
        fail(f"missing {rel}")
    return path.read_text(encoding="utf-8", errors="replace")


def require(text: str, needle: str, where: str) -> None:
    if needle not in text:
        fail(f"{where} is missing the NVIDIA text {needle!r}")


def reject(text: str, needle: str, where: str) -> None:
    if needle in text:
        fail(f"{where} still contains {needle!r}")


def source_files(root: Path, tree: str) -> list[Path]:
    base = root / "src/apps" / tree
    if not base.is_dir():
        fail(f"missing app tree {tree}")
    found = [path for path in base.rglob("*") if path.suffix in SOURCE_SUFFIXES and path.is_file()]
    if not found:
        fail(f"{tree} has no sources")
    return found


def check_no_mainstream_edits(root: Path) -> None:
    for tree in TREES:
        for path in source_files(root, tree):
            rel = path.relative_to(root).as_posix()
            if rel == PAYLOAD:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            reject(text, "mainstream change", rel)
            reject(text, "mainstream patch", rel)


def check_nvidia_text(root: Path) -> None:
    appsrc = read(
        root, "src/apps/sample_apps/deepstream-appsrc-cuda-test/deepstream_appsrc_cuda_test_app.c"
    )
    require(appsrc, "gst_element_link_many (streammux, pgie, nvvidconv2, tee, NULL)", "appsrc-cuda")
    require(appsrc, "gst_element_link_many (nvosd, sink, NULL)", "appsrc-cuda")
    require(appsrc, "gst_pad_link (tee_source_pad1, osd_sink_pad)", "appsrc-cuda")
    require(appsrc, 'g_print ("EOS received in Appsink********\\n");', "appsrc-cuda")
    reject(appsrc, "appsink_eos", "appsrc-cuda")
    reject(appsrc, "gst_element_link_many (streammux, pgie, tee, NULL)", "appsrc-cuda")
    reject(appsrc, 'g_signal_connect (appsink, "eos"', "appsrc-cuda")

    image = read(
        root, "src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c"
    )
    require(
        image,
        "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)",
        "image-decode",
    )
    reject(image, "memory:SystemMemory", "image-decode")
    reject(image, "memory:VAMemory", "image-decode")
    reject(image, "gst_pad_query_caps", "image-decode")

    action = read(
        root,
        "src/apps/sample_apps/deepstream-3d-action-recognition/deepstream_3d_action_recognition.cpp",
    )
    require(
        action,
        "gst_caps_features_contains(features, GST_CAPS_FEATURES_NVMM)",
        "3d-action",
    )
    reject(action, "nvmm-convert", "3d-action")

    dewarper = read(
        root, "src/apps/sample_apps/deepstream-dewarper-test/deepstream_dewarper_test.c"
    )
    require(
        dewarper,
        "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)",
        "dewarper",
    )
    reject(dewarper, "memory:VAMemory", "dewarper")
    reject(dewarper, '"va-memory"', "dewarper")

    ipc = read(root, "src/apps/sample_apps/deepstream-ipc-test/deepstream_ipc_test_app.c")
    require(ipc, '"file-loop", TRUE', "ipc-test")
    reject(ipc, '"file-loop", FALSE', "ipc-test")

    ipc_sr = read(
        root, "src/apps/reference_apps/deepstream-ipc-test-sr/deepstream_ipc_test_app.c"
    )
    require(ipc_sr, '"file-loop", TRUE', "ipc-test-sr")
    reject(ipc_sr, '"file-loop", FALSE', "ipc-test-sr")

    vt = read(
        root, "src/apps/reference_apps/deepstream-ipc-test-sr/video_template_impl/vt_impl.cpp"
    )
    require(vt, "DSCustomLibraryBase::SetInitParams(params);", "ipc-test-sr custom lib")
    require(vt, "m_outputThread = new std::thread(&Algorithm::OutputThread, this);", "ipc-test-sr custom lib")
    reject(vt, "m_caps_ready", "ipc-test-sr custom lib")

    pose = read(
        root,
        "src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream_pose_estimation_app.cpp",
    )
    require(
        pose,
        "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)",
        "bodypose",
    )
    require(pose, '"ll-lib-file"', "bodypose")
    reject(pose, "nvmm-convert", "bodypose")
    reject(pose, "MAINSTREAM_BODYPOSE_TRACKER_LIB", "bodypose")
    reject(pose, "MAINSTREAM_BODYPOSE_TRACKER_CONFIG", "bodypose")

    schema = read(root, "includes/nvdsmeta_schema.h")
    require(schema, "typedef struct NvDsJoint {", "frozen schema header")
    require(schema, "typedef struct NvDsJoints {", "frozen schema header")
    payload = read(root, PAYLOAD)
    require(payload, "typedef struct BodyPosePayloadJoint {", "bodypose payload")
    require(payload, "typedef struct BodyPosePayloadJoints {", "bodypose payload")
    reject(payload, "typedef struct NvDsJoint", "bodypose payload")
    reject(payload, "typedef struct NvDsJoints", "bodypose payload")

    analytics = read(
        root, "src/apps/sample_apps/deepstream-nvdsanalytics-test/deepstream_nvdsanalytics_test.cpp"
    )
    require(
        analytics,
        "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)",
        "nvdsanalytics",
    )
    require(analytics, "libnvds_nvmultiobjecttracker.so", "nvdsanalytics")
    reject(analytics, "MAINSTREAM_HOST_MEMORY", "nvdsanalytics")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", required=True)
    args = parser.parse_args()
    root = Path(args.repo).resolve()
    check_no_mainstream_edits(root)
    check_nvidia_text(root)
    print(MARKER)
    print("eight app trees match the NVIDIA sources")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
