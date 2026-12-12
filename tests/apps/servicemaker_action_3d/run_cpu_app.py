"""CPU run of the unchanged 3D action recognition app (main() contract).

The app takes one YAML graph, attaches its label/FPS probe to the node named
"pgie" and runs until EOS. Stand-in elements (action_meta_standin.cpp) supply
the preprocess ROI classifier metadata that nvdspreprocess and nvinfer would
attach on a GPU; LD_PRELOAD of action_display_fail_shim.cpp exhausts the
display meta pool.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

GRAPH = """deepstream:
  nodes:
  - type: videotestsrc
    name: src
    properties:
      num-buffers: 60
  - type: smactionmeta
    name: meta
  - type: identity
    name: pgie
  - type: smactioncheck
    name: check
  - type: fakesink
    name: sink
    properties:
      sync: false
  edges:
    src: meta
    meta: pgie
    pgie: check
    check: sink
"""


def run(app: str, args: list[str], env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [app, *args], env=env, text=True, capture_output=True, timeout=120, check=False
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", required=True)
    parser.add_argument("--plugin-dir", required=True)
    parser.add_argument("--shim", required=True)
    options = parser.parse_args()

    env = dict(os.environ)
    env["GST_PLUGIN_PATH"] = options.plugin_dir
    # The stand-ins register only on request and into a private registry,
    # never into the user's default one.
    registry_dir = tempfile.TemporaryDirectory()
    env["GST_REGISTRY"] = str(Path(registry_dir.name) / "registry.bin")
    env["MAINSTREAM_GST_TEST_STUBS"] = "1"
    failures: list[str] = []

    def expect(condition: bool, message: str, result: subprocess.CompletedProcess[str]) -> None:
        if not condition:
            failures.append(f"{message}\n--- stdout\n{result.stdout}\n--- stderr\n{result.stderr}")

    usage = run(options.app, [], env)
    expect(usage.returncode == 0 and "Usage:" in usage.stdout, "no argument prints usage", usage)

    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        text = directory / "graph.txt"
        text.write_text(GRAPH)
        wrong = run(options.app, [str(text)], env)
        expect(
            wrong.returncode == 0 and "Invalid File Type" in wrong.stdout,
            "a non-YAML file is refused",
            wrong,
        )

        missing = run(options.app, [str(directory / "absent.yaml")], env)
        expect(
            missing.returncode == 255 and missing.stderr.strip() != "",
            "an unreadable YAML graph fails with -1",
            missing,
        )

        graph = directory / "graph.yaml"
        graph.write_text(GRAPH)
        ok = run(options.app, [str(graph)], env)
        expect(ok.returncode == 0, "the CPU graph runs to EOS", ok)
        expect("display text: Label: walk" in ok.stdout, "result_label reaches the OSD", ok)
        expect("display text: Label: ride_bike" in ok.stdout, "pResult_label wins", ok)
        expect("FPS(cur/avg):" in ok.stdout, "FPS is reported every 30 batches over a 50-frame window", ok)

        starved = dict(env)
        starved["LD_PRELOAD"] = options.shim
        starved["SM_ACTION_FAIL_DISPLAY_META"] = "1"
        empty = run(options.app, [str(graph)], starved)
        expect(empty.returncode == 0, "display meta exhaustion is not fatal", empty)
        expect(
            "Failed to acquire display metadata" in empty.stdout,
            "display meta exhaustion is reported",
            empty,
        )
        expect("display text:" not in empty.stdout, "no display text without display meta", empty)

    for failure in failures:
        print(f"FAIL: {failure}", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
