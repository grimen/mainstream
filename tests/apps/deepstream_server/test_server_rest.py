#!/usr/bin/env python3
"""Exercise the unmodified upstream deepstream-server's documented REST flow."""

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import yaml


def request(port, path, data=None):
    args = ["curl", "--silent", "--show-error", "--max-time", "3", "-w", "\n%{http_code}"]
    if data is not None:
        args += ["-X", "POST", "-H", "Content-Type: application/json", "-d", json.dumps(data)]
    args.append(f"http://127.0.0.1:{port}{path}")
    out = subprocess.check_output(args, text=True, stderr=subprocess.DEVNULL)
    body, status = out.rsplit("\n", 1)
    return int(status), json.loads(body)


def expect(port, path, data, reason):
    status, body = request(port, path, data)
    assert status == 200, (path, status, body)
    assert body.get("reason") == reason, (path, body)


def clip(path):
    subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "videotestsrc",
            "num-buffers=240",
            "pattern=ball",
            "!",
            "video/x-raw,format=I420,width=320,height=240,framerate=30/1",
            "!",
            "x264enc",
            "tune=zerolatency",
            "speed-preset=ultrafast",
            "!",
            "h264parse",
            "!",
            "mp4mux",
            "!",
            "filesink",
            f"location={path}",
        ],
        check=True,
        timeout=45,
    )


def main():
    if len(sys.argv) != 5:
        raise SystemExit("usage: test_server_rest.py APP PLUGINS LOGGER_STANDIN SAMPLE_YAML")
    app, plugins, logger, sample_yaml = sys.argv[1:]
    for name in ("curl", "gst-launch-1.0", "gst-inspect-1.0"):
        if subprocess.run(["which", name], capture_output=True).returncode:
            print(f"SKIP: {name} unavailable")
            return
    for element in ("videotestsrc", "x264enc", "h264parse", "mp4mux", "filesink"):
        if subprocess.run(["gst-inspect-1.0", element], capture_output=True).returncode:
            print(f"SKIP: optional GStreamer element {element} unavailable")
            return
    with tempfile.TemporaryDirectory(prefix="server-host-") as tmp:
        work = Path(tmp)
        first, added = work / "first.mp4", work / "added.mp4"
        clip(first)
        clip(added)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = yaml.safe_load(Path(sample_yaml).read_text())
        assert config["rest-server"]["within_multiurisrcbin"] == 1
        config["multiurisrcbin"].update(
            {
                "uri-list": first.as_uri(),
                "port": port,
                "live-source": 0,
                "width": 320,
                "height": 240,
                "max-batch-size": 2,
                "file-loop": 1,
            }
        )
        config["multiurisrcbin"].pop("config-file-path", None)
        config["osd"].update({"process-mode": 0, "display-text": 0})
        config["tiler"].update({"width": 640, "height": 480})
        config["primary-gie"].update({"plugin-type": 0, "config-file-path": "infer.txt"})
        config["analytics"].update({"enable": 1, "config-file": "analytics.txt"})
        (work / "config.yml").write_text(yaml.safe_dump(config))
        (work / "infer.txt").write_text(
            "[property]\nbatch-size=2\nprocess-mode=1\ngie-unique-id=1\ninterval=0\n"
        )
        (work / "analytics.txt").write_text(
            "[property]\nenable=1\nconfig-width=320\nconfig-height=240\n"
        )
        (work / "config_preprocess.txt").write_text("[property]\nenable=0\n")
        env = os.environ.copy()
        env["GST_PLUGIN_PATH"] = os.pathsep.join((plugins, logger))
        env["GST_REGISTRY"] = str(work / "registry.bin")
        # The logger stand-in registers only on request, with this private registry.
        env["MAINSTREAM_GST_TEST_STUBS"] = "1"
        env["NVDS_SERVER_APP_PERF_MODE"] = "0"
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        logpath = work / "app.log"
        with logpath.open("w") as log:
            proc = subprocess.Popen(
                [app, "config.yml"], cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT
            )
            try:
                for _ in range(100):
                    if proc.poll() is not None:
                        raise AssertionError("app exited before REST was ready")
                    try:
                        status, _ = request(port, "/api/v1/health/get-dsready-state")
                        if status == 200:
                            break
                    except (subprocess.CalledProcessError, ValueError):
                        pass
                    time.sleep(0.1)
                else:
                    raise AssertionError("REST server did not become ready")
                payload = {
                    "key": "sensor",
                    "value": {
                        "camera_id": "cam1",
                        "camera_name": "added",
                        "camera_url": added.as_uri(),
                        "change": "camera_add",
                    },
                }
                expect(port, "/api/v1/stream/add", payload, "STREAM_ADD_SUCCESS")
                for _ in range(50):
                    status, info = request(port, "/api/v1/stream/get-stream-info")
                    if status == 200 and "cam1" in json.dumps(info):
                        break
                    time.sleep(0.1)
                else:
                    raise AssertionError("added stream absent from stream-info")
                expect(
                    port,
                    "/api/v1/infer/set-interval",
                    {"stream": {"stream_id": "1", "interval": 2}},
                    "INFER_INTERVAL_UPDATE_SUCCESS",
                )
                expect(
                    port,
                    "/api/v1/analytics/reload-config",
                    {"stream": {"config_file_path": str(work / "analytics.txt")}},
                    "RELOAD_CONFIG_UPDATE_SUCCESS",
                )
                for _ in range(60):
                    log.flush()
                    if "FRAME source=1" in logpath.read_text():
                        break
                    time.sleep(0.1)
                else:
                    raise AssertionError("new source produced no observed frame")
                payload["value"]["change"] = "camera_remove"
                expect(port, "/api/v1/stream/remove", payload, "STREAM_REMOVE_SUCCESS")
                for _ in range(50):
                    status, info = request(port, "/api/v1/stream/get-stream-info")
                    if status == 200 and "cam1" not in json.dumps(info):
                        break
                    time.sleep(0.1)
                else:
                    raise AssertionError("removed stream still present in stream-info")
                expect(port, "/api/v1/app/quit", {"stream": {"app_quit": 1}}, "QUIT_SUCCESS")
                assert proc.wait(timeout=12) == 0, "app did not exit cleanly"
            except Exception:
                log.flush()
                print(logpath.read_text(), flush=True)
                raise
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
        output = logpath.read_text()
        print(output)
        assert "FRAME source=1" in output, "added source produced no observed frame"
        assert "Deleting pipeline" in output, "app did not tear down pipeline"
        assert "ERROR from element" not in output, "pipeline reported error"
        print("PASS: unmodified deepstream-server REST add/remove/reload/quit")


if __name__ == "__main__":
    main()
