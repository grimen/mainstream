# Optical-flow anomaly anomaly acceptance

The unmodified `deepstream-anomaly-detection-test` binary is compiled from the
shipped `.c` and linked against mainstream. The shipped
`dsanomaly_pgie_config.txt` is not edited. A run-directory file of that same
relative name points at a tiny ONNX graph and
`NvDsInferParseCustomAnomalyCorridor`, which emits the known travel corridor
for a generated moving rectangle.

Clips are 1280×720. The rectangle carries a translating texture so nvof's
block match has a unique displacement inside the object. `dsdirection` must
label that corridor with the matching arrow, and the `nvofvisual` RGBA buffer
must show that hue on the moving rectangle while a static corner stays dark.

Device identity is read from `/sys/class/drm/renderD128` and `rocminfo`.
The required GPU is the RX 7900 XT: PCI 1002:744c, gfx1100, renderD128.
`HIP_VISIBLE_DEVICES=0` is set only on the app process. The Radeon 780M
(renderD129, gfx1103) is the display GPU and is not the acceptance device.
`WAYLAND_DISPLAY` and `DISPLAY` are unset on the child so `nveglglessink`
uses its fakesink backend instead of opening a window.

```
cmake -S src -B build/host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ctest --test-dir build/host -V -R '^flow_anomaly_amd_accept$'
```

`flow_anomaly_cpu_contract` checks the oracle without launching the app. The AMD
test returns 77 only when `/dev/kfd` or `renderD128` is absent.
