# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU contract for the anomaly acceptance oracle. No GPU process is started."""

import tempfile
import unittest
from pathlib import Path

import harness

ROC_7900 = """
Agent 2
  Name:                    gfx1100
  Marketing Name:          AMD Radeon RX 7900 XT
  Device Type:             GPU
  Chip ID:                 29772(0x744c)
Agent 3
  Name:                    gfx1103
  Marketing Name:          AMD Radeon 780M
  Device Type:             GPU
  Chip ID:                 6400(0x1900)
"""

ROC_780 = """
Agent 2
  Name:                    gfx1103
  Marketing Name:          AMD Radeon 780M
  Device Type:             GPU
  Chip ID:                 6400(0x1900)
"""


def synthetic(
    motion: str,
    *,
    glyph=None,
    flowx=64.0,
    flowy=0.0,
    left=None,
    top=None,
    width=None,
    height=None,
    hit=20,
    max_r=128,
    max_g=0,
    max_b=0,
    bg=0,
    arch="gfx1100",
    backend="migraphx",
    target="gpu",
    mem=2,
    eos=True,
    parser=True,
    frames=5,
):
    manifest = harness.load_manifest()
    spec = manifest["directions"][motion]
    glyph = spec["glyph"] if glyph is None else glyph
    corridor = spec["corridor"]
    left = corridor[0] if left is None else left
    top = corridor[1] if top is None else top
    width = corridor[2] if width is None else width
    height = corridor[3] if height is None else height
    lines = [
        f"FLOW_ANOMALY_HIP name=AMD Radeon RX 7900 XT arch={arch} pciBusID=3 "
        "pciDeviceID=29772 integrated=0 device=0",
        f"onnx compiled backend={backend} target={target}",
    ]
    if parser:
        lines.append("FLOW_ANOMALY_PARSER corridor=1,2,3,4 net=64x36")
    lines.append(
        f"DIRECTION frame=0 left={left:.2f} top={top:.2f} width={width:.2f} "
        f"height={height:.2f} glyph= flowx=0.000 flowy=0.000 text=0"
    )
    for frame in range(1, frames + 1):
        lines.append(
            f"DIRECTION frame={frame} left={left:.2f} top={top:.2f} width={width:.2f} "
            f"height={height:.2f} glyph={glyph} flowx={flowx:.3f} flowy={flowy:.3f} text=0 {glyph}"
        )
        lines.append(
            f"VISUAL frame={frame} w=1280 h=720 hit={hit} band_n=100 "
            f"max_r={max_r} max_g={max_g} max_b={max_b} bg_r={bg} bg_g={bg} bg_b={bg} bg_n=256"
        )
        lines.append(f"NVOF frame={frame} mem={mem}")
    if eos:
        lines.append("End of stream")
    return "\n".join(lines) + "\n"


class AnomalyContract(unittest.TestCase):
    def test_manifest_matches_direction_table(self):
        manifest = harness.load_manifest()
        self.assertEqual(list(manifest["directions"]), list(harness.DIRECTION_ORDER))
        for motion, spec in manifest["directions"].items():
            self.assertEqual(spec["glyph"], harness.GLYPH[motion])
        self.assertEqual(manifest["device"]["device"], "0x744c")
        self.assertEqual(manifest["device"]["arch"], "gfx1100")
        self.assertEqual(manifest["device"]["render_node"], "renderD128")

    def test_rocminfo_selects_7900_xt_not_780m(self):
        agent = harness.select_7900_xt(ROC_7900)
        self.assertEqual(agent["name"], "gfx1100")
        self.assertIn("7900 XT", agent["marketing"])
        with self.assertRaises(RuntimeError):
            harness.select_7900_xt(ROC_780)

    def test_right_motion_passes(self):
        manifest = harness.load_manifest()
        result = harness.evaluate(synthetic("right"), "right", manifest)
        self.assertGreaterEqual(result["direction_frames"], 5)
        self.assertGreaterEqual(result["visual_frames"], 5)
        harness.evaluate(
            synthetic("right", hit=2288, max_r=128, max_g=128, max_b=0), "right", manifest
        )
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", hit=20, max_r=10, max_g=128), "right", manifest)

    def test_each_cardinal_direction_passes(self):
        manifest = harness.load_manifest()
        cases = {
            "right": (64.0, 0.0, 128, 0, 0),
            "left": (-64.0, 0.0, 0, 128, 128),
            "down": (0.0, -64.0, 40, 0, 128),
            "up": (0.0, 64.0, 0, 128, 0),
        }
        for motion, (flowx, flowy, red, green, blue) in cases.items():
            harness.evaluate(
                synthetic(motion, flowx=flowx, flowy=flowy, max_r=red, max_g=green, max_b=blue),
                motion,
                manifest,
            )

    def test_eos_alone_is_not_acceptance(self):
        manifest = harness.load_manifest()
        with self.assertRaises(RuntimeError):
            harness.evaluate("End of stream\n", "right", manifest)

    def test_wrong_or_swapped_direction_fails(self):
        manifest = harness.load_manifest()
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", glyph="⇐"), "right", manifest)
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", flowx=-64.0, flowy=0.0), "right", manifest)

    def test_rect_must_be_the_corridor(self):
        manifest = harness.load_manifest()
        with self.assertRaises(RuntimeError):
            harness.evaluate(
                synthetic("right", left=10, top=10, width=20, height=20), "right", manifest
            )

    def test_background_and_cpu_compile_fail(self):
        manifest = harness.load_manifest()
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", bg=80), "right", manifest)
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", target="ref"), "right", manifest)
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", arch="gfx1103"), "right", manifest)
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", mem=0), "right", manifest)
        with self.assertRaises(RuntimeError):
            harness.evaluate(synthetic("right", hit=0, max_r=0), "right", manifest)

    def test_shipped_app_and_config_stay_nvidia(self):
        source = harness.APP_C.read_text()
        config = harness.SHIPPED_CFG.read_text()
        self.assertIn('PGIE_CONFIG_FILE  "dsanomaly_pgie_config.txt"', source)
        self.assertIn("nveglglessink", source)
        self.assertIn("resnet18_trafficcamnet_pruned.onnx", config)
        self.assertNotIn("NvDsInferParseCustomAnomalyCorridor", config)

    def test_upstream_submodule_app_and_config_stay_nvidia(self):
        anomaly = harness.ROOT / "examples/nvidia/deepstream_reference_apps/anomaly"
        source = (
            anomaly / "apps/deepstream-anomaly-detection-test/deepstream_anomaly_detection_test.c"
        ).read_text()
        config = (
            anomaly / "apps/deepstream-anomaly-detection-test/dsanomaly_pgie_config.txt"
        ).read_text()
        self.assertIn('PGIE_CONFIG_FILE  "dsanomaly_pgie_config.txt"', source)
        self.assertIn("nveglglessink", source)
        self.assertIn("resnet18_trafficcamnet_pruned.onnx", config)
        self.assertNotIn("NvDsInferParseCustomAnomalyCorridor", config)

    def test_model_hash_is_stable(self):
        manifest = harness.load_manifest()
        with tempfile.TemporaryDirectory() as tmp:
            first = Path(tmp) / "a.onnx"
            second = Path(tmp) / "b.onnx"
            harness.write_model(first, manifest)
            harness.write_model(second, manifest)
            self.assertEqual(harness.sha256(first), harness.sha256(second))
            self.assertGreater(first.stat().st_size, 0)


if __name__ == "__main__":
    unittest.main()
