# Savant flagship demo

An unmodified [Savant](https://github.com/insight-platform/Savant) module on the
mainstream AMD backend. It covers the whole pipeline in one run:

| Step | Element |
| --- | --- |
| decode the road-traffic clip | `uridecodebin` (Savant embedded source) |
| detect people and vehicles | `nvinfer@detector`, YOLO11n ONNX through MIGraphX |
| give each object an ID | `nvtracker` with the open IOU tracker (`libnvds_nvmot_iou.so`) |
| draw boxes, labels and track IDs | Savant's `NvDsDrawFunc` |
| encode and hand off | H.264 through Savant's ZeroMQ sink |
| write the result | Savant's `video_files.py` sink adapter |

## Run it

```sh
just savant-setup   # once: Savant checkout, venv, model, clip, build
just savant-demo    # writes build/savant_demo/road-traffic/road_traffic/video.mov
```

`savant-setup` runs [`setup.sh`](setup.sh). It installs the distro's
GStreamer Python plugin loader, creates `.venv` (or `$SAVANT_VENV`) with Savant,
savant-rs 1.15.1 and the ROCm CuPy and OpenCV wheels, fetches the hash-pinned
YOLO11n model and clip, and builds mainstream with Savant's frame-meta
libraries. Re-running it skips what is already in place. On Arch without root
it unpacks the `gst-python` package into the virtualenv instead of installing it.

`savant-demo` runs [`demo.py`](demo.py). It prints a frame counter, then the
detections and track counts per label and the path of the output video. Logs
are in `build/savant_demo/module.log` and `sink.log`. The first run compiles
the model with MIGraphX and caches it in `build/savant_demo-cache/`; the counter
stays at 0 for a minute or two meanwhile. `metadata.json` next to the video lists
every object, with the track ID in `object_id`.

Options: `just savant-demo --video other.mp4 --out /tmp/demo --timeout 1200`.

## Requirements

An AMD GPU with ROCm 7 (`/dev/kfd`, `/dev/dri/renderD128`) and the host
packages from `sudo sh scripts/install-cpu-deps.sh`. The output is H.264
because HEVC encode on VCN is still open in
[#1214](https://github.com/grimen/mainstream/issues/1214).

The full Savant sample suite has its own setup in
[`tests/apps/savant_compat`](../../tests/apps/savant_compat/README.md).
