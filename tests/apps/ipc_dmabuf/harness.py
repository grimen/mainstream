#!/usr/bin/env python3
"""Unmodified deepstream-ipc-test server and client on AMD."""

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-ipc-test/deepstream_ipc_test_app.c"
SHIPPED_CONFIG = ROOT / "src/apps/sample_apps/deepstream-ipc-test/dsipctest_pgie_config.txt"
WIDTH = 1280
HEIGHT = 720
FRAMES = 4


def run(command, **kwargs):
    result = subprocess.run(command, text=True, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(command)}")
    return result


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(path.read_bytes())
    return digest.hexdigest()


def find_model() -> Path:
    env = os.environ.get("IPC_DMABUF_MODEL") or os.environ.get("MAINSTREAM_MODELS_DIR")
    candidates = []
    if env:
        candidates.append(Path(env))
        candidates.append(Path(env) / "yolo11n.onnx")
    candidates.extend(
        [
            ROOT / "tests/models/yolo11n.onnx",
            ROOT / "docs/research/inference/models/yolo11n.onnx",
            Path.home() / "Dev/mainstream-models/docs/research/inference/models/yolo11n.onnx",
        ]
    )
    for path in candidates:
        if path.is_file():
            return path
    raise RuntimeError("MODEL_MISSING yolo11n.onnx")


def find_image() -> Path:
    path = ROOT / "tests/apps/sample_test1/person_clip.jpg"
    if not path.is_file():
        raise RuntimeError(f"IMAGE_MISSING {path}")
    return path


def write_config(dest: Path, model: Path) -> None:
    dest.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                f"onnx-file={model}",
                "model-engine-file=",
                "batch-size=1",
                "network-mode=0",
                "num-detected-classes=80",
                "interval=0",
                "gie-unique-id=1",
                "network-type=0",
                "cluster-mode=2",
                "process-mode=1",
                "model-color-format=0",
                "maintain-aspect-ratio=1",
                "symmetric-padding=1",
                "infer-dims=3;640;640",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.10",
                "topk=20",
                "nms-iou-threshold=0.45",
                "",
            ]
        )
    )


def libraries(build: Path) -> list[Path]:
    names = ("nvdsgst_meta", "nvds_meta", "nvbufsurface", "nvbufsurftransform")
    found = []
    for name in names:
        matches = list(build.rglob(f"lib{name}.a"))
        if len(matches) != 1:
            raise RuntimeError(f"required {name} library missing or ambiguous in {build}")
        found.append(matches[0])
    return found


def compile_app(build: Path, work: Path) -> Path:
    if not Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file():
        raise RuntimeError("HIP headers are required")
    libs = libraries(build)
    packages = ["gstreamer-1.0", "gstreamer-allocators-1.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    app = work / "deepstream-ipc-test-app"
    command = [
        "cc",
        "-O2",
        f"-I{HERE}",
        f"-I{ROOT / 'includes'}",
        "-I/opt/rocm/include",
        "-I/opt/cuda/include",
        *cflags,
        str(APP_C),
        str(HERE / "nvmessage.c"),
        str(HERE / "event_observer.c"),
        "-Wl,--wrap=gst_element_factory_make",
        "-Wl,--start-group",
        *map(str, libs),
        "-Wl,--end-group",
        *gst_libs,
        "-L/opt/rocm/lib",
        "-lamdhip64",
        "-ldl",
        "-lpthread",
        "-lm",
        *ARCHIVE_LDFLAGS,
        "-o",
        str(app),
    ]
    run(command)
    return app


def make_clip(image: Path, dest: Path) -> None:
    run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-loop",
            "1",
            "-i",
            str(image),
            "-frames:v",
            str(FRAMES),
            "-vf",
            f"scale={WIDTH}:{HEIGHT}",
            "-r",
            "30",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            str(dest),
        ]
    )


def count_token(text: str, token: str) -> int:
    return text.count(token)


def assert_output(server_text: str, client_text: str, planned_shutdown: bool) -> None:
    fail_tokens = (
        "IPC_DMABUF_FAIL",
        "ERROR from element",
        "One element could not be created",
        "Elements could not be linked",
        "Decodebin did not pick nvidia decoder plugin",
        "Failed to create",
    )
    for label, text in (("server", server_text), ("client", client_text)):
        for token in fail_tokens:
            if token in text:
                raise RuntimeError(f"{label} log contains {token}")
        if not planned_shutdown and "End of stream" not in text:
            raise RuntimeError(f"{label} did not reach EOS")
        if "IPC_DMABUF_DEVICE: name=" not in text or "integrated=0" not in text:
            raise RuntimeError(f"{label} did not report a discrete GPU")
        if "7900" not in text and "Navi" not in text and "gfx1100" not in text:
            raise RuntimeError(f"{label} device is not the 7900 XT")
    server_frames = count_token(server_text, "IPC_DMABUF_SERVER dmabuf=1")
    client_frames = count_token(client_text, "Frame Number =")
    client_device = count_token(client_text, "IPC_DMABUF_CLIENT mem=2 imported=1 dmabuf=1 device=1")
    if "IPC_DMABUF_SINK_INNER unixfdsink" not in server_text:
        raise RuntimeError("server did not use unixfdsink")
    if "IPC_DMABUF_SRC_INNER unixfdsrc" not in client_text:
        raise RuntimeError("client did not use unixfdsrc")
    if server_frames < client_frames or client_frames < FRAMES:
        raise RuntimeError(f"frame counts server={server_frames} client={client_frames}")
    if client_device < client_frames:
        raise RuntimeError("a client frame was not an imported device DMA-BUF")
    objects = 0
    for line in client_text.splitlines():
        marker = "Number of objects = "
        if marker in line:
            objects += int(line.split(marker, 1)[1].split()[0])
    if objects < 1:
        raise RuntimeError("detections were zero")
    print(
        f"PASS frames={client_frames} objects={objects} "
        f"server_dmabuf={server_frames} client_device={client_device}"
    )


def gpu_accept(build: Path) -> None:
    if os.environ.get("IPC_DMABUF_ALLOW_GPU") != "1":
        raise RuntimeError("IPC_DMABUF_ALLOW_GPU=1 is required")
    model = find_model()
    image = find_image()
    print(f"MODEL: {model} sha256={sha256(model)}")
    print(f"IMAGE: {image} sha256={sha256(image)}")
    plugin_dir = build / "gst-plugins"
    with tempfile.TemporaryDirectory(prefix="ipc-dmabuf-") as tmp:
        work = Path(tmp)
        write_config(work / "dsipctest_pgie_config.txt", model)
        app = compile_app(build, work)
        clip = work / "clip.mp4"
        make_clip(image, clip)
        socket = work / "ipc.sock"
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["NV_IPC_TEST_PERF_MODE"] = "1"
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        client_log = work / "client.log"
        server_log = work / "server.log"
        client_file = client_log.open("w")
        server_file = server_log.open("w")
        client = subprocess.Popen(
            [str(app), "client", f"ipc://{socket}"],
            cwd=work,
            env=env,
            stdout=client_file,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        try:
            deadline = time.time() + 60
            while time.time() < deadline:
                if client.poll() is not None:
                    break
                if "Running" in client_log.read_text(errors="replace"):
                    break
                time.sleep(0.2)
            server = subprocess.Popen(
                [str(app), "server", clip.resolve().as_uri(), str(socket)],
                cwd=work,
                env=env,
                stdout=server_file,
                stderr=subprocess.STDOUT,
                start_new_session=True,
            )
            try:
                deadline = time.time() + 900
                while (
                    count_token(client_log.read_text(errors="replace"), "Frame Number =") < FRAMES
                ):
                    if client.poll() not in (None, 0):
                        raise RuntimeError(
                            f"client exited before IPC completed: {client.returncode}"
                        )
                    if server.poll() not in (None, 0):
                        raise RuntimeError(
                            f"server exited before IPC completed: {server.returncode}"
                        )
                    if time.time() >= deadline:
                        raise subprocess.TimeoutExpired("IPC client/server", 900)
                    time.sleep(0.2)
                if server.poll() is not None or client.poll() is not None:
                    raise RuntimeError("IPC process exited before planned shutdown")
                server.terminate()
                client.terminate()
                server_rc = server.wait(timeout=10)
                client_rc = client.wait(timeout=10)
                if server_rc not in (0, -15) or client_rc not in (0, -15):
                    raise RuntimeError(
                        f"unexpected IPC exit: server={server_rc} client={client_rc}"
                    )
            except subprocess.TimeoutExpired:
                server.kill()
                client.kill()
                raise
            finally:
                server_file.close()
        finally:
            if client.poll() is None:
                client.kill()
                client.wait(timeout=10)
            client_file.close()
        server_text = server_log.read_text(errors="replace")
        client_text = client_log.read_text(errors="replace")
        sys.stdout.write(server_text)
        sys.stdout.write(client_text)
        assert_output(server_text, client_text, planned_shutdown=True)
    print("AMD_OK issue=449")


def cpu_check() -> None:
    app = APP_C.read_text()
    shipped = SHIPPED_CONFIG.read_text()
    logger = (ROOT / "src/libs/gstelements/nvdslogger/gstnvdslogger.c").read_text()
    unixfd = (ROOT / "src/libs/gstelements/unixfd/gstnvunixfd.c").read_text()
    if "resnet18_trafficcamnet_pruned.onnx" not in shipped:
        raise RuntimeError("shipped config was replaced")
    if '"file-loop", TRUE' not in app:
        raise RuntimeError("NVIDIA file-loop TRUE is missing")
    if '"file-loop", FALSE' in app or "file-loop-eos.patch" in app:
        raise RuntimeError("file-loop FALSE force is still present")
    if "transform_ip" not in logger or "fps-measurement-interval-sec" not in logger:
        raise RuntimeError("nvdslogger does not measure frames")
    if "stand-in" in logger.lower() and "not the test3" not in logger:
        raise RuntimeError("nvdslogger looks like the test stand-in")
    if "advertise_nvmm" not in unixfd or "not a pixel copy" not in unixfd:
        raise RuntimeError("nvunixfdsrc NVMM relabel is missing")
    if "NvDsInferParse" + "IpcDmabufFixed" in (HERE / "harness.py").read_text():
        raise RuntimeError("fixed-box parser is not the detector")
    print("CPU_OK issue=449")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("cpu-check", "gpu-accept"))
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    if args.mode == "cpu-check":
        cpu_check()
    else:
        if not args.build:
            raise SystemExit("--build is required")
        gpu_accept(args.build)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        sys.exit(1)
