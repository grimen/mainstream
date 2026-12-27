# Dev shell and host packages

`sh scripts/bootstrap-dev.sh` installs Nix and checks the dev shell.
`sudo sh scripts/install-cpu-deps.sh` installs the distro packages the tests
call, then `--check` fails if one is missing. The Nix shell
(`nix develop`) provides the same CPU set, including GStreamer and
`gst-libav`. HIP stays at `/opt/rocm`. The shell only prepends
`/opt/rocm/lib` to `LD_LIBRARY_PATH` and points
`GST_PLUGIN_SYSTEM_PATH_1_0` at the Nix plugins.

## What is already a setup dependency

| What failed | Where it is required |
|---|---|
| `avdec_h264` / `avenc_mpeg4` missing, or a test only passes with `GST_PLUGIN_PATH=/nix/store/.../gst-libav` | `gst-libav` (Arch) and `gstreamer1.0-libav` (Debian) in `scripts/install-cpu-deps.sh`. The Nix shell ships the same plugin. `--check` requires both elements. Do not paste a store path into the environment. |
| `ModuleNotFoundError: numpy` from the pyds suite | `python-numpy` / `python3-numpy` in that same script, and `pkgs.python3Packages.numpy` in `flake.nix`. |

This machine had NumPy and did not have `gst-libav` installed. The green
runs used the Nix copy of `gst-libav` through the plugin path instead of
the package the setup script already names.

After `install-cpu-deps.sh --check` passes, configure from a normal shell
so `pkg-config` is `/usr/bin/pkg-config`. A `build/` configured inside
`nix develop` links Nix GStreamer while `/usr/bin/gcc` links host
`libstdc++`. The Nix plugin scanner does not search `/usr/lib`, so those
plugins fail to load (`libstdc++.so.6: cannot open shared object file`).
Clear that cache with `just clean` and run `just test` again outside the
Nix shell.

On the current um890pro (CMake 4.4, ROCm 7.2), an empty HIP compiler id followed
by `unsupported CUDA gpu architecture: gfx1100` means the compiler-id link could
not find `libamdhip64`. This host also needs `CPATH` for `hip/hip_runtime.h`.
Configure with ROCm's include/library paths and explicit package root, using the
host toolchain:

```sh
env -i HOME="$HOME" PATH=/opt/rocm/bin:/usr/local/bin:/usr/bin:/bin \
  CPATH=/opt/rocm/include LIBRARY_PATH=/opt/rocm/lib \
  LD_LIBRARY_PATH=/opt/rocm/lib \
  cmake -B build -S src -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm
```

Do not set `HIPCXX=/opt/rocm/bin/hipcc` for this case; it makes CMake infer the
wrong ROCm root. Confirm `CMAKE_HIP_COMPILER_ID` is `Clang` before building.

## Do not invent a second toolchain

Host ROCm's `libamd_comgr.so.3` wants a newer glibc than the Nix shell.
The binaries Codex ran were built with the host compiler (`/usr/bin/gcc`)
and run with host `ctest`. That loads COMGR. Forcing `CC` at the Nix gcc
wrapper, putting Nix `ld` first, or prepending `/usr/lib` to
`LD_LIBRARY_PATH` mixes the two libcs. A Nix program then dies with
`__pointer_chk_guard`. Wrapping every Nix executable to paper over that
is not a setup step.

`just test` and `just test-asan` pass `-j1` when `/dev/kfd` exists. Two
HIP processes on the RX 7900 XT fault a context. The desktop holding the
render node is not the problem.

`just clean` is `git clean -fdX build`. `build/BUILD.md` and `build/build.sh`
are tracked. `rm -rf build` deletes those files.

## Lessons from the #309 bring-up

These are the mistakes that cost a day. The fix is the setup above. Do not
rebuild a private loader, a `~/.cache` wrapper directory, or a hand-written
`LD_LIBRARY_PATH`.

| Mistake | What it caused | What to do |
|---|---|---|
| Ran `sudo sh scripts/install-cpu-deps.sh` from `~/Work`. | `No such file or directory`. The script lives in the mainstream checkout. | `cd` to the checkout first. |
| Treated a missing `avdec_h264` as a Nix path problem and set `GST_PLUGIN_PATH` to a `/nix/store/.../gst-libav` directory. | The suite looked green while this machine had never installed the package the setup script already lists. | Install `gst-libav` / `gstreamer1.0-libav`. `--check` requires `avdec_h264` and `avenc_mpeg4`. |
| Configured inside `nix develop` and also forced `/usr/bin/gcc`. | Plugins linked Nix GStreamer and host `libstdc++`. The Nix plugin scanner does not search `/usr/lib`, so load failed with `libstdc++.so.6: cannot open shared object file`. `librdkafka.so.1` failed the same way. | One world. After `--check` passes, configure in a normal shell (`pkg-config` is `/usr/bin/pkg-config`). A Nix-only shell is the other valid world: Nix gcc and Nix pkg-config together. |
| Prepended `/usr/lib` onto `LD_LIBRARY_PATH` for every child of `ctest`, then wrapped every Nix ELF so those children would survive. | Host `radeonsi` could load (it needs host libm, `GLIBC_2.43`). Nix tools such as `mktemp` then died with `__pointer_chk_guard` / `GLIBC_PRIVATE`. The wrapper dir shadowed `rm`, and the next shell start deleted its own `rm`. | The shell prepends `/opt/rocm/lib` only. Do not prepend `/usr/lib`. Do not wrap Nix executables. |
| VA encode/decode "fell through" to `x264enc`, and `vajpegdec` was reported missing. | Same split loader. Nix libm was already in the process, so `dlopen` of `/usr/lib/dri/radeonsi_drv_video.so` failed `GLIBC_2.43 not found`. The element then picked the software encoder. | Host-linked build, host `ctest`, `LIBVA_DRIVERS_PATH=/usr/lib/dri` only if you are in the Nix shell. A 0.02 s skip that says "no H.264 VA encode on renderD128" was this driver failure, not a GPU with no encoder. |
| Used Nix Python against Nix GStreamer plugins and host PyGObject. | `videotestsrc` lost `num-buffers` and `appsrc` lost `caps`. Two copies of `libgobject` were in the process. | Host Python with host GStreamer after the setup check. The Nix shell's Python is the match for the Nix plugins, and it needs `numpy` (now in the flake). |
| `hipMemcpy` of a VA/DMABUF pointer after `hipSetDevice`. | ROCm 7.2's `hipExternalMemoryGetMappedBuffer` leaves the recorded device id at 0. `hipMemcpy` follows that id and runs on ordinal 0. `hipPointerGetAttributes().device` stays 0. On this box ordinal 0 is the 7900 XT, so an import done on the 780M faults HSA node 1. | `hipSetDevice` immediately before `hipImportExternalMemory` (`vaInitialize` moves the current device). Copy the import with a kernel on the caller stream (`nvbst_copy_plane_kernel`). Do not `hipMemcpy` that pointer. |
| Read "GPU node-1" as the iGPU. | HSA node 0 is the CPU. Node 1 is the RX 7900 XT (HIP ordinal 0, gfx1100, `renderD128`, PCI `0000:03:00.0`, `1002:744c`). Node 2 is the Radeon 780M (ordinal 1, gfx1103, `renderD129`, PCI `0000:c8:00.0`, `1002:1900`). The monitors are on the 780M. | Name the PCI id or the HIP ordinal. `rocm-smi --showpids` before a GPU test. One HIP process at a time. |
| `ctest -j` while `/dev/kfd` exists. | Two compute processes on the 7900 XT fault each other's context. | `just test` already passes `-j1` when `/dev/kfd` exists. |
| `cmake -G Ninja` on a directory that was first configured as Unix Makefiles, or a new `CC`/`CFLAGS`/`LDFLAGS` on a dirty cache. | CMake keeps the first generator and the first compiler flags. The Ninja switch fails until the cache is gone. | `just clean`, then configure again with no extra `-D` flags. HIP architectures default to `gfx1100;gfx1103`. |
| Trusted `~/.cache/gstreamer-1.0/registry.*.bin` after packages changed. | A partial registry hid an installed `h264parse`, so `install-cpu-deps.sh --check` and configure failed although the package was there. | The Justfile and the CLI use `build/gst-registry.bin` (override with `GST_REGISTRY`). Deleting the stale `~/.cache` file also works; GStreamer rebuilds it. |
| Ran `just savant-setup` in a `build/` first configured by `just ds-setup` (seen on the host; `just build` caches the system Python the same way). | The cache kept the system Python's `Python3`/pybind11 lookups, so pysavantboost was skipped: `SAVANT_COMPAT_ENABLE_AMD requires the portable pysavantboost binding`. | `setup.sh` now reconfigures with `cmake --fresh` when the cached `Python3_EXECUTABLE` is not the venv's. The CLI turns the test tree off only for a new `build/`, and `just build` turns it back on. |
| Committed `docs/research/inference/B4-RESULTS.md` after a test run. | `tests/libs/infer/providers/migraphx/functional/test_functional.c` rewrites that file (`NOT RUN`, `GPU: unknown`). | `git checkout -- docs/research/inference/B4-RESULTS.md` before committing. |
| Left `output-instance-mask` on the nvinfer rejection list after the key parsed. | `test_unsupported_config_key_gate` expected a failure. A successful parse replaces `NvInferCfg` (default `batch-size` 1), so the following rejected keys also failed "preserves last valid config". | Assert the portable key, and repeat `batch-size` in that config. Keep proprietary loaders and `layer-device-precision` as rejections. |
| Passed only `libnvds_rest_server.a` into the unchanged `deepstream-server` Makefile. | REST metrics call `nvds_otel_*`. A static archive does not carry CMake `PUBLIC` link libraries, so `deepstream_server_host_rest` failed at `ld` on `nvds_otel_start`. | Pass `libnvds_otel.a` and `pkg-config --libs openssl` on that `LIBS` line. Do not edit the sample Makefile. |
| Treated a torn Grok window during the suite as a memory leak. | At 22:00 and 22:06 on 2026-09-29 the kernel logged `amdgpu: init_user_pages: Failed to get user pages: -14` (EFAULT) while HIP tests pinned host pages on the 7900 XT. The window is on the 780M. Black bars and a leftover line of text were a half-repainted frame. There was no GPU reset, and the process did not grow. | Check `journalctl -k` for `init_user_pages` before calling it a leak. A later repaint replaces the frame. |

## ROCm installed, no AMD GPU

A device-memory `NvBufSurface` cannot be created on a host where ROCm finds no
GPU, so elements that must output device memory report a flow error. Set
`MAINSTREAM_CPU_NVMM_ALIAS=1` to run such a pipeline on the CPU: device surfaces
are then held in host memory. The variable has no effect when a GPU is present.
