#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract oracle for the unchanged IPC super-resolution server/client."""

from __future__ import annotations

import re
import sys
from pathlib import Path

FRAMES = 8
INPUT = (224, 224)
OUTPUT = (672, 672)  # unchanged sample's configured 3x SR output
SERVER = re.compile(r"^IPC_SUPER_RESOLUTION_SERVER frame=(\d+) width=(\d+) height=(\d+)$", re.M)
CLIENT = re.compile(
    r"^IPC_SUPER_RESOLUTION_CLIENT frame=(\d+) dmabuf=(0|1) import_hits=(-?\d+) copy_hits=(-?\d+)$", re.M
)
SR = re.compile(r"^IPC_SUPER_RESOLUTION_SR frame=(\d+) width=(\d+) height=(\d+)$", re.M)


def assert_run(server_log: str, client_log: str) -> None:
    servers = [tuple(map(int, row)) for row in SERVER.findall(server_log)]
    clients = [tuple(map(int, row)) for row in CLIENT.findall(client_log)]
    assert len(servers) >= len(clients) >= FRAMES
    servers = servers[:FRAMES]
    clients = clients[:FRAMES]
    assert [row[0] for row in servers] == list(range(FRAMES)), servers
    assert [row[0] for row in clients] == list(range(FRAMES)), clients
    assert all(row[1:] == INPUT for row in servers), servers
    assert all(row[1] == 1 and row[2] > 0 and row[3] == 0 for row in clients), clients
    assert all(clients[i][2] > clients[i - 1][2] for i in range(1, FRAMES)), clients
    srs = [tuple(map(int, row)) for row in SR.findall(client_log)][:FRAMES]
    assert [row[0] for row in srs] == list(range(FRAMES)), srs
    assert all(row[1:] == OUTPUT for row in srs), srs
    assert "m_tensor_width:672, m_tensor_height:672" in client_log
    assert "End of stream" in client_log or "destroy_pipeline end" in client_log
    assert "ERROR from element" not in server_log + client_log


def test_contract_mutations() -> None:
    server = "\n".join(f"IPC_SUPER_RESOLUTION_SERVER frame={i} width=224 height=224" for i in range(FRAMES))
    client = (
        "\n".join(
            f"IPC_SUPER_RESOLUTION_CLIENT frame={i} dmabuf=1 import_hits={i + 1} copy_hits=0"
            for i in range(FRAMES)
        )
        + "\n"
        + "\n".join(f"IPC_SUPER_RESOLUTION_SR frame={i} width=672 height=672" for i in range(FRAMES))
        # the unchanged video template library prints its configured tensor size
        + "\nm_tensor_width:672, m_tensor_height:672"
    )
    server += "\nEnd of stream\n"
    client += "\nEnd of stream\n"
    assert_run(server, client)
    mutations = (
        client.replace("copy_hits=0", "copy_hits=1", 1),
        client.replace("import_hits=1", "import_hits=-1", 1),
        client.replace("width=672", "width=671", 1),
        client.replace("End of stream", "", 1),
        client.replace("m_tensor_width:672", "m_tensor_width:640", 1),
        client.replace("IPC_SUPER_RESOLUTION_SR frame=3", "IPC_SUPER_RESOLUTION_SR frame=9", 1),
    )
    for mutant in mutations:
        try:
            assert_run(server, mutant)
        except AssertionError:
            continue
        raise AssertionError("contract mutation accepted")


def main() -> int:
    if len(sys.argv) == 1:
        test_contract_mutations()
        print("IPC super-resolution contract oracle self-check passed")
        return 0
    if len(sys.argv) != 3:
        print("usage: test_contract.py SERVER_LOG CLIENT_LOG", file=sys.stderr)
        return 2
    assert_run(Path(sys.argv[1]).read_text(), Path(sys.argv[2]).read_text())
    print("IPC super-resolution app contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
