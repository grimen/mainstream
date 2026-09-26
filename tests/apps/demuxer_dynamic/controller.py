# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Drive the documented stream REST API while the unmodified sample runs."""
import http.client
import json
import os
import sys
import time

port = int(sys.argv[1])
log_path = sys.argv[2]
pid = int(sys.argv[3])
uris = ["file://" + os.path.join(os.path.dirname(log_path), f"stream{i}.mp4") for i in (0, 1, 2)]


def alive():
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


def post(path, camera_id, uri, change):
    body = json.dumps({"key": "sensor", "value": {
        "camera_id": camera_id, "camera_url": uri, "change": change}})
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    conn.request("POST", path, body, {"Content-Type": "application/json"})
    resp = conn.getresponse()
    result = resp.read().decode("utf-8", "replace")
    conn.close()
    print(f"REST {change} {camera_id}: HTTP {resp.status} {result}", flush=True)
    if resp.status != 200 or ("SUCCESS" not in result and change != "app_quit"):
        raise RuntimeError(f"{path} failed: HTTP {resp.status} {result}")


def wait_for(needle, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if os.path.exists(log_path) and needle in open(log_path, encoding="utf-8", errors="replace").read():
            return
        if not alive():
            raise RuntimeError(f"sample exited before {needle}")
        time.sleep(0.05)
    raise TimeoutError(f"sample did not print {needle}")


# The REST server starts in READY; poll a harmless GET until it accepts connections.
deadline = time.monotonic() + 15
while True:
    try:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
        conn.request("GET", "/version")
        conn.getresponse().read()
        conn.close()
        break
    except OSError:
        if time.monotonic() > deadline or not alive():
            raise RuntimeError("REST server did not start")
        time.sleep(0.1)

for i in (0, 1, 2):
    post("/api/v1/stream/add", f"cam{i}", uris[i], "camera_add")
    wait_for(f"Pad added: src_{i}")
    wait_for(f"create_branch: source_id: {i}")
# app/quit enables pipeline EOS once the last finite clip reaches EOS.
conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
conn.request("POST", "/api/v1/app/quit", '{"stream":{"app_quit":true}}',
             {"Content-Type": "application/json"})
resp = conn.getresponse()
result = resp.read().decode("utf-8", "replace")
print(f"REST app_quit: HTTP {resp.status} {result}", flush=True)
if resp.status != 200 or "QUIT_SUCCESS" not in result:
    raise RuntimeError("app/quit failed")

for i in (2, 1):
    post("/api/v1/stream/remove", f"cam{i}", uris[i], "camera_remove")
    wait_for(f"Pad deleted: src_{i}")
