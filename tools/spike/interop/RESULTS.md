# Packet S — raw measurements (2026-09-19)

Box: UM890 Pro + XFX RX 7900 XT eGPU (OCuLink/GPP `00:01.1`, PCIe 4.0 x4 @ 16 GT/s) + 780M iGPU.
Stack: ROCm 7.2.4, HIP 7.2.53211, Mesa 26.2.2, libva 1.24. See DESIGN.md §6.1 for the policy read-out.

```
===== spike_devmatch =====
HIP devices: 2
render nodes: 2
HIP[0] AMD Radeon RX 7900 XT        gcn=gfx1100    pci=0000:03:00.0
  /dev/dri/renderD129    pci=0000:c8:00.0 guard=MISMATCH-REJECT expect=reject
  /dev/dri/renderD128    pci=0000:03:00.0 guard=BIND expect=bind
HIP[1] AMD Radeon 780M Graphics     gcn=gfx1103    pci=0000:c8:00.0
  /dev/dri/renderD129    pci=0000:c8:00.0 guard=BIND expect=bind
  /dev/dri/renderD128    pci=0000:03:00.0 guard=MISMATCH-REJECT expect=reject
devmatch: 2 bound, 2 rejected; false_accept=0 false_reject=0
guard: PASS

===== spike_roundtrip /dev/dri/renderD128 (7900 XT) =====
VA 1.24 on /dev/dri/renderD128 pci=0000:03:00.0  HIP[0] AMD Radeon RX 7900 XT (gfx1100)
surface 1920x1080 fmt=0x3231564e planes=2 objects=1 mod[0]=0x0 (LINEAR) pitch0=2048 obj_size0=3342336
roundtrip kernel+sync: 1.497 ms/frame (1920x1080, 300 frames)
copies: 0 (no hipMemcpy, no vaMapBuffer on this path)
verify mmap-sees-hip-write: PASS (mismatches=0)
budget: PASS (limit 2.000 ms/frame @1080p)

===== spike_modifiers /dev/dri/renderD128 (7900 XT) =====
VA 1.24 on /dev/dri/renderD128 pci=0000:03:00.0  HIP[0] AMD Radeon RX 7900 XT (gfx1100)
default-1080p      fmt=0x3231564e mod[0]=0x200000028a01f04 (AMD_FMT tile_ver=4 tile=31 dcc=0) planes=2 objects=1 pitch0=2048
  -> 1.453 ms/frame (HIP kernel+sync, 500 iters)
forced-linear-1080p fmt=0x3231564e mod[0]=0x0 (LINEAR) planes=2 objects=1 pitch0=2048
  -> 1.448 ms/frame (HIP kernel+sync, 500 iters)
default-4K         fmt=0x3231564e mod[0]=0x200000028a01f04 (AMD_FMT tile_ver=4 tile=31 dcc=0) planes=2 objects=1 pitch0=4096
  -> 5.615 ms/frame (HIP kernel+sync, 500 iters)
forced-linear-4K   fmt=0x3231564e mod[0]=0x0 (LINEAR) planes=2 objects=1 pitch0=3840
  -> 5.617 ms/frame (HIP kernel+sync, 500 iters)

===== spike_importcache /dev/dri/renderD128 (7900 XT) =====
VA 1.24 on /dev/dri/renderD128 pci=0000:03:00.0  HIP[0] AMD Radeon RX 7900 XT (gfx1100)
import-once: pool import 0.40 ms total (n=16), steady 1.437 ms/frame
re-import:   0.111 ms/frame avg (import+map+destroy only, no kernel)
verdict: cache REQUIRED (policy: import-once)

===== spike_roundtrip /dev/dri/renderD129 (780M, secondary) =====
VA 1.24 on /dev/dri/renderD129 pci=0000:c8:00.0  HIP[1] AMD Radeon 780M Graphics (gfx1103)
surface 1920x1080 fmt=0x3231564e planes=2 objects=1 mod[0]=0x0 (LINEAR) pitch0=2048 obj_size0=3342336
roundtrip kernel+sync: 8.829 ms/frame (1920x1080, 300 frames)
copies: 0 (no hipMemcpy, no vaMapBuffer on this path)
verify mmap-sees-hip-write: PASS (mismatches=0)
budget: FAIL (limit 2.000 ms/frame @1080p)

===== spike_modifiers /dev/dri/renderD129 (780M, secondary) =====
VA 1.24 on /dev/dri/renderD129 pci=0000:c8:00.0  HIP[1] AMD Radeon 780M Graphics (gfx1103)
default-1080p      fmt=0x3231564e mod[0]=0x200000010401b04 (AMD_FMT tile_ver=4 tile=27 dcc=0) planes=2 objects=1 pitch0=2048
  -> 8.676 ms/frame (HIP kernel+sync, 500 iters)
forced-linear-1080p fmt=0x3231564e mod[0]=0x0 (LINEAR) planes=2 objects=1 pitch0=2048
  -> 8.564 ms/frame (HIP kernel+sync, 500 iters)
default-4K         fmt=0x3231564e mod[0]=0x200000010401b04 (AMD_FMT tile_ver=4 tile=27 dcc=0) planes=2 objects=1 pitch0=3840
  -> 34.398 ms/frame (HIP kernel+sync, 500 iters)
forced-linear-4K   fmt=0x3231564e mod[0]=0x0 (LINEAR) planes=2 objects=1 pitch0=3840
  -> 34.031 ms/frame (HIP kernel+sync, 500 iters)
```
