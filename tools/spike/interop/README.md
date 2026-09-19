# Packet S — VA↔HIP interop spikes

Self-contained measurements for `docs/research/interop/DESIGN.md` §6.
No library code. B1 consumes the numbers and the `nv_va_pci_devices_match` guard.

```sh
tools/spike/interop/run.sh /dev/dri/renderD128   # RX 7900 XT on the UM890 eGPU box
tools/spike/interop/run.sh /dev/dri/renderD129   # 780M iGPU (optional)
```

| Program | Criterion |
|---|---|
| `spike_roundtrip` | zero-copy VA→HIP kernel write, <2 ms/frame @1080p |
| `spike_modifiers` | default vs forced-linear modifier + kernel time |
| `spike_devmatch` | PCI BDF guard (HIP gpu-id ↔ render node) |
| `spike_importcache` | import-once vs re-import-per-frame |
