#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Relink one regression with an unchanged engine, without editing frozen builds."""

import argparse
import json
import shlex
import shutil
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--baseline-engine", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    build, output = args.build.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    directory = build / "libs/gstelements/nvinfer"
    flags = {}
    for line in (
        (directory / "CMakeFiles/gstelements_nvinfer.dir/flags.make").read_text().splitlines()
    ):
        if line.startswith(("C_DEFINES =", "C_INCLUDES =", "C_FLAGS =")):
            key, value = line.split("=", 1)
            flags[key.strip()] = shlex.split(value)
    obj = output / "nvinfer_engine.c.o"
    command = [
        "cc",
        *flags["C_DEFINES"],
        *flags["C_INCLUDES"],
        *flags["C_FLAGS"],
        "-c",
        str(args.baseline_engine.resolve()),
        "-o",
        str(obj),
    ]
    subprocess.run(command, check=True)
    archive = output / "libgstelements_nvinfer.a"
    shutil.copyfile(directory / archive.name, archive)
    subprocess.run(["ar", "r", str(archive), str(obj)], check=True)
    test_dir = build / "tests/libs/gstelements/nvinfer"
    link = shlex.split(
        (test_dir / "CMakeFiles/test_nvinfer_custom_parser.dir/link.txt").read_text()
    )
    link[link.index("-o") + 1] = str(output / "test-baseline")
    link = [str(archive) if part.endswith("/libgstelements_nvinfer.a") else part for part in link]
    subprocess.run(link, cwd=test_dir, check=True)
    record = {"compile": command, "link": link, "baseline_source": str(args.baseline_engine)}
    with (output / "test.log").open("w") as log:
        record["returncode"] = subprocess.run(
            [str(output / "test-baseline")], stdout=log, stderr=subprocess.STDOUT
        ).returncode
    (output / "commands.json").write_text(json.dumps(record, indent=2) + "\n")
    print((output / "test.log").read_text())


if __name__ == "__main__":
    main()
