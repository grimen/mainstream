#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Export measured three-run throughput and ratio plots for the parity report."""

import argparse
import json
from pathlib import Path

BASELINE = (474.026667, 860.093333, 943.936667, 858.31, 795.746667)
CELLS = ("n1_b1_tracker0", "n4_b4_tracker0", "n8_b8_tracker0", "n4_b4_tracker1", "n16_b16_tracker0")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    import matplotlib

    matplotlib.use("Agg")
    from matplotlib import pyplot as plt

    data = json.loads((args.root / "final-comparison.json").read_text())
    rows = [next(row for row in data["summary"] if row["cell"] == cell) for cell in CELLS]
    if any(row["target_status"] == "incomplete" for row in rows):
        parser.error("complete three-run useful-rate evidence required")
    plt.rcParams.update({"font.size": 10, "svg.fonttype": "none"})
    fig, axes = plt.subplots(2, 1, figsize=(10, 7), constrained_layout=True)
    x = list(range(5))
    axes[0].bar([i - 0.25 for i in x], BASELINE, 0.23, color="#9CA3AF", label="Historical pipeline")
    for offset, key, color, label in (
        (0, "gpu", "#2563EB", "Final pipeline"),
        (0.25, "provider", "#16834A", "Public provider"),
    ):
        values = [row[key + "_fps"] for row in rows]
        spans = [row[key + "_range"] for row in rows]
        axes[0].bar(
            [i + offset for i in x],
            values,
            0.23,
            color=color,
            label=label,
            yerr=[
                [v - span[0] for v, span in zip(values, spans, strict=True)],
                [span[1] - v for v, span in zip(values, spans, strict=True)],
            ],
            capsize=3,
            error_kw={"linewidth": 1},
        )
    labels = ["N1 / B1", "N4 / B4", "N8 / B8", "N4 / B4 + IOU", "N16 / infer B4"]
    axes[0].set_xticks(x, labels)
    axes[0].set_ylabel("Useful frames or samples / second")
    axes[0].set_title("YOLOv8s FP16 · RX 7900 XT · three 300-second runs")
    axes[0].legend(loc="upper left", ncol=3, fontsize=9)
    axes[0].set_ylim(0, 1700)
    ratios = [100 * row["pipeline_provider_ratio"] for row in rows]
    axes[1].bar(x, ratios, 0.55, color="#2563EB")
    axes[1].axhline(95, color="#B45309", linestyle="--", linewidth=1.5, label="95% working target")
    for i, value in enumerate(ratios):
        axes[1].text(i, value + 1.5, f"{value:.1f}%", ha="center")
    axes[1].set_xticks(x, labels)
    axes[1].set_ylim(0, 115)
    axes[1].set_ylabel("Pipeline / matched provider (%)")
    axes[1].legend(loc="lower right")
    for axis in axes:
        axis.spines[["top", "right"]].set_visible(False)
        axis.set_axisbelow(True)
        axis.grid(axis="y", alpha=0.15)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(args.output.with_suffix(".svg"))
    fig.savefig(args.output.with_suffix(".png"), dpi=160)
    plt.close(fig)


if __name__ == "__main__":
    main()
