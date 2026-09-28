#!/usr/bin/env python3
"""Live sender/receiver contract for the unmodified DeepStream NMOS sample (#440)."""
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
from urllib.error import URLError
from urllib.request import Request, urlopen

NODE = "/x-nmos/node/v1.3"
CONN = "/x-nmos/connection/v1.1/single"


def available(factory):
    return subprocess.run(["gst-inspect-1.0", factory], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, check=False).returncode == 0


def free_port(tcp=False):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM if tcp else socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def request(port, path, method="GET", data=None):
    payload = None if data is None else json.dumps(data).encode()
    req = Request(f"http://127.0.0.1:{port}{path}", data=payload, method=method,
                  headers={"Content-Type": "application/json"})
    with urlopen(req, timeout=2) as response:
        return json.loads(response.read())


def await_resources(process, port, kind, label):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        assert process.poll() is None, f"{kind} sample exited before IS-04 discovery"
        try:
            resources = request(port, f"{NODE}/{kind}")
            matches = [item for item in resources if item.get("label") == label]
            if len(matches) == 1:
                return matches[0]["id"]
        except (URLError, TimeoutError, OSError, json.JSONDecodeError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"IS-04 {kind} did not list {label}")


def sdp(resource_id, port):
    return ("v=0\r\n"
            "o=- 1 1 IN IP4 127.0.0.1\r\n"
            "s=NMOS sample loopback audio\r\n"
            "t=0 0\r\n"
            f"a=x-nvds-id:{resource_id}\r\n"
            f"m=audio {port} RTP/AVP 97\r\n"
            "c=IN IP4 127.0.0.1\r\n"
            "a=x-nvds-iface-ip:127.0.0.1\r\n"
            "a=rtpmap:97 L24/48000/2\r\n"
            "a=ptime:1.000\r\n")


def stop(process):
    if process.poll() is None:
        process.send_signal(signal.SIGINT)
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)
    return process.returncode


def main():
    required = ["audiotestsrc", "rtpL24pay", "rtpL24depay", "rawaudioparse",
                "udpsrc", "udpsink", "autoaudiosink"]
    missing = [name for name in required if not available(name)]
    if missing:
        print("SKIP optional GStreamer plugins absent: " + ", ".join(missing))
        return 77

    with tempfile.TemporaryDirectory(prefix="nmos-sample-") as directory:
        root = Path(directory)
        rtp_port = free_port()
        sender_http, receiver_http = free_port(True), free_port(True)
        assert sender_http != receiver_http
        (root / "sender.sdp").write_text(sdp("sink-0", rtp_port))
        (root / "receiver.sdp").write_text(sdp("source-0", rtp_port))
        (root / "sender.ini").write_text(
            f"[application]\nseed=nmos-sender\nhost-name=localhost\nhttp-port={sender_http}\n"
            "[sender0]\nenable=1\ntype=1\nsdp-file=sender.sdp\n")
        (root / "receiver.ini").write_text(
            f"[application]\nseed=nmos-receiver\nhost-name=localhost\nhttp-port={receiver_http}\n"
            "[receiver0]\nenable=1\ntype=1\nsdp-file=receiver.sdp\n")

        env = os.environ.copy()
        env["GST_DEBUG"] = "rtpL24depay:6"
        env["GST_DEBUG_NO_COLOR"] = "1"
        processes = []
        logs = []
        failure = None
        try:
            for mode, config in [(0, "receiver.ini"), (1, "sender.ini")]:
                log = (root / f"mode-{mode}.log").open("w+")
                logs.append(log)
                processes.append(subprocess.Popen([sys.argv[1], "-c", str(root / config),
                                                   "-m", str(mode)], cwd=root, env=env,
                                                  stdin=subprocess.PIPE, stdout=log,
                                                  stderr=subprocess.STDOUT))
            receiver_id = await_resources(processes[0], receiver_http, "receivers", "source-0")
            sender_id = await_resources(processes[1], sender_http, "senders", "sink-0")

            request(receiver_http, f"{CONN}/receivers/{receiver_id}/staged", "PATCH",
                    {"sender_id": sender_id, "master_enable": True,
                     "activation": {"mode": "activate_immediate"}})
            active_receiver = request(receiver_http, f"{CONN}/receivers/{receiver_id}/active")
            assert active_receiver["master_enable"] is True
            request(sender_http, f"{CONN}/senders/{sender_id}/staged", "PATCH",
                    {"master_enable": True, "activation": {"mode": "activate_immediate"}})
            active_sender = request(sender_http, f"{CONN}/senders/{sender_id}/active")
            assert active_sender["master_enable"] is True
            receiver_resource = request(receiver_http, f"{NODE}/receivers/{receiver_id}")
            sender_resource = request(sender_http, f"{NODE}/senders/{sender_id}")
            assert receiver_resource["subscription"]["active"] is True
            assert receiver_resource["subscription"]["sender_id"] == sender_id
            assert sender_resource["subscription"]["active"] is True

            deadline = time.monotonic() + 7
            while time.monotonic() < deadline:
                assert all(proc.poll() is None for proc in processes), "sample exited during RTP"
                logs[0].flush()
                receiver_log = (root / "mode-0.log").read_text(errors="replace")
                match = re.search(r"^.*rtpL24depay.*got payload of [1-9][0-9]* bytes.*$",
                                  receiver_log, re.IGNORECASE | re.MULTILINE)
                if match:
                    print("receiver RTP trace: " + match.group(0)[:300])
                    break
                time.sleep(0.1)
            else:
                raise AssertionError("receiver depayloader did not process RTP")
            print("NMOS IS-04 resources, IS-05 activation and receiver RTP: ok")
        except Exception as exc:
            failure = exc
            for log in logs:
                log.flush()
            for mode in range(len(logs)):
                print(f"--- mode {mode} ---\n" + (root / f"mode-{mode}.log").read_text(
                    errors="replace")[-12000:], file=sys.stderr)
        finally:
            results = [stop(process) for process in processes]
            for log in logs:
                log.close()
            if failure is not None:
                raise failure
            assert all(code == 0 for code in results), f"sample exit codes: {results}"
    return 0


if __name__ == "__main__":
    sys.exit(main())
