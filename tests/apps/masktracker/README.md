# MaskTracker upstream-app acceptance

The AMD test runs the unmodified `deepstream-app` with byte-identical copies of the pinned NVIDIA SDK snapshot's FP16 MaskTracker configuration files. The canonical `deepstream_reference_apps` submodule remains pinned separately; its INT8 configuration is not currently an accepted AMD path. The staging directory supplies the pinned open detector, moving clip, and Mainstream tracker at the paths named by the FP16 files. It does not patch the app or configuration, inject `LD_PRELOAD`, or use CUDA/TensorRT stubs.

The application writes its own KITTI tracks and `out.mp4`. The observer decodes the source and rendered video with FFmpeg, scales each KITTI bbox to the rendered image, and measures changed pixels inside that bbox while excluding its outer three pixels to reject border-only output. The independent oracle requires:

- at least three advancing frames;
- one persistent ID spanning at least two frame indices and moving by at least one pixel;
- rendered changes covering more than five percent of every tracked bbox, with active pixels inside that bbox;
- at least one SAM2 memory update with the pinned open tracker path and SHA-256;
- the configured MP4 and clean EOS.

The CPU unit tests exercise the oracle and provenance checks only; they are not app execution evidence. Run the real acceptance through `masktracker_amd_acceptance` in an AMD-enabled Mainstream build. The run script checks for the RX 7900 XT and refuses to start while `/dev/kfd` is busy.
