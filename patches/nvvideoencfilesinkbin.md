# Issue #909: production nvvideoencfilesinkbin

The unmodified TAO pose-classification application requires the DeepStream
`nvvideoencfilesinkbin` factory. Mainstream previously provided only a test-only
stand-in for a different application, which cannot be used for conformance.

This packet adds `src/libs/gstelements/nvvideoencfilesinkbin/` and registers it
from `src/libs/CMakeLists.txt`. The implementation uses Mainstream's production
`nvv4l2h264enc`/`nvv4l2h265enc` elements, the matching parser, `qtmux`, and
`filesink`; it does not forward or discard buffers. It supports the output path,
bitrate, codec, hardware/software preference, GPU ID, and container properties
used by the stock applications.
