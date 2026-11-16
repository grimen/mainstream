# Mainstream CPU video demo

This is a real Mainstream video pipeline with **no inference**. It uses a generated test source, stream batching, OSD, and H.264 file output. It is intended to verify the CPU runtime on hosts without a supported AMD/MIGraphX inference stack.

```bash
mainstream run .
mainstream diagnose .
mainstream benchmark .
```

The run writes `output.mp4`. Use `mainstream run . --headless` for a fake sink. To use your own video instead of the generated source, run `mainstream run . --source /path/to/video.mp4`.

For real YOLO detection on a supported AMD host, create a project with `mainstream create detector --template detect`.
