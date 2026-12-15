# Mainstream AMD / Portable PipeTuner

Clean-room, zero-dependency pipeline parameter tuner for AMD ROCm / MIGraphX and
CPU DeepStream-compatible pipelines (`docs:Pipetuner-guide.html`).

## Capabilities

- **Search strategies:** `grid`, reproducible seeded `random`, and `coordinate`
  local refinement across `nvinfer` `[property]` and `[class-attrs-all]` keys
  (`batch-size`, `network-mode`, `cluster-mode`, `interval`,
  `pre-cluster-threshold`, `nms-iou-threshold`, etc.).
- **Portable validation:** validates every candidate config against
  `src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md` (rejects TensorRT-only
  `network-mode=3` and proprietary keys).
- **Multi-objective optimization & Pareto frontier:** enforces hard constraints
  (`min_fps`, `min_map50`, `max_latency_ms`, `max_vram_mb`), writes
  `best_nvinfer_config.txt`, `trials.json`, `pareto.json`, and `summary.json`.

## Usage

```sh
python3 tools/pipetuner/tuner.py tune \
  --spec tune_spec.json --output ./tune_out \
  --eval-cmd "python3 bench_trial.py {nvinfer_config} {trial_dir}"

python3 tools/pipetuner/tuner.py pareto --trials ./tune_out/trials.json
```
