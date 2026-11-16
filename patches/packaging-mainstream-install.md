# Mainstream staged runtime install

`src/CMakeLists.txt` includes `cmake/MainstreamInstall.cmake` after all runtime
targets are defined. The additive module installs production executables under `bin`,
shared libraries under `lib`, and GStreamer modules under `lib/gst-plugins` for the
container and future native packages. Test and isolated plugin targets are excluded.
The root build enables position-independent code so HIP objects can link into shared
plugins. It does not install NVIDIA proprietary artifacts or change runtime behavior.
