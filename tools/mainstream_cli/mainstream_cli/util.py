# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import json
import os
import re
import shlex
import subprocess
import tempfile
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any


class CliError(Exception):
    def __init__(self, message: str, code: int = 1):
        super().__init__(message)
        self.code = code


@dataclass
class CommandResult:
    args: list[str]
    returncode: int
    stdout: str
    stderr: str

    @property
    def output(self) -> str:
        return self.stdout + self.stderr


def run_command(
    args: Sequence[str | Path],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    timeout: int = 60,
) -> CommandResult:
    argv = [str(arg) for arg in args]
    try:
        proc = subprocess.run(
            argv,
            cwd=cwd,
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except FileNotFoundError:
        return CommandResult(argv, 127, "", f"command not found: {argv[0]}\n")
    except subprocess.TimeoutExpired as exc:
        stdout = exc.stdout.decode() if isinstance(exc.stdout, bytes) else exc.stdout or ""
        stderr = exc.stderr.decode() if isinstance(exc.stderr, bytes) else exc.stderr or ""
        return CommandResult(argv, 124, stdout, stderr + f"\ntimed out after {timeout}s\n")
    return CommandResult(argv, proc.returncode, proc.stdout, proc.stderr)


def atomic_write(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            stream.write(content)
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except FileNotFoundError:
            pass
        raise


def write_json(path: Path, value: Any) -> None:
    atomic_write(path, json.dumps(value, indent=2, sort_keys=True) + "\n")


def print_json(value: Any) -> None:
    print(json.dumps(value, indent=2, sort_keys=True))


def redact_text(value: str, home: Path | None = None) -> str:
    redacted = re.sub(
        r"\b([A-Za-z][A-Za-z0-9+.-]*://)[^/@\s]+@",
        r"\1<redacted>@",
        value,
    )
    redacted = re.sub(
        r"([?&](?:token|api_key|apikey|access_token|password|signature|sig|key)=)[^&\s]+",
        r"\1<redacted>",
        redacted,
        flags=re.IGNORECASE,
    )
    home = home or Path.home()
    home_text = str(home)
    if home_text and home_text != "/":
        redacted = redacted.replace(home_text, "~")
    redacted = re.sub(r"(?<![A-Za-z0-9])/(?:home|Users)/[^/\s:]+", "~", redacted)
    return redacted


def command_text(args: Sequence[str | Path]) -> str:
    return redact_text(shlex.join(str(arg) for arg in args))


def result_payload(command: str, ok: bool, **values: Any) -> dict[str, Any]:
    return {"schema": "mainstream.result.v1", "command": command, "ok": ok, **values}
