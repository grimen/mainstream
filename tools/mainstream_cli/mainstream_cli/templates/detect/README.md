# Mainstream YOLO detection demo

This project runs real YOLO11n ONNX inference through Mainstream's AMD HIP/MIGraphX backend. It does not use NVIDIA TensorRT and does not accept dummy inference as success.

```bash
mainstream run .
mainstream diagnose .
mainstream benchmark .
```

The first run downloads the pinned, SHA256-verified YOLO11n model into `models/` and creates a short H.264 clip from the bundled person image. MIGraphX compilation can take several minutes on the first run. Output is written to `output.mp4`; per-frame detection labels are written under `kitti/`.

Use another file or stream with `mainstream run . --source /path/to/video.mp4`. Use `--headless` for a fake sink. A supported AMD device, ROCm/HIP, VA-API, and MIGraphX are required for real detection; run `mainstream diagnose .` if setup fails.
