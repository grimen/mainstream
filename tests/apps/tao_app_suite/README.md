# TAO app suite

Thirteen named TAO paths plus `tao_app_suite_contract`. The hashed app sources stay the upstream files. The manifest still lists nvOCDR (`c_nvocdr`, `py_nvocdr`) as `open_backend_absent`; those two are not registered here, because `nvocdr_apps_nvocdr` runs both unmodified nvOCDR apps on the open `libnvocdr_impl.so`.

`tests/fixtures/tao_app_suite/manifest.json` pins media, models, configs, the observer, the probe, and the expected box, label, mask coverage, plate, or pose class. A model that fails to compile is fixed in the generator and re-pinned before a counting run. The two counting passes do not rebuild those inputs.

AMD acceptance:

```sh
env -u HIP_VISIBLE_DEVICES TAO474_AMD_ACCEPT=1 \
  ctest --test-dir build/host -R '^tao_app_suite_' -j1 --output-on-failure
```

Without `TAO474_AMD_ACCEPT=1` every app test skips. The observer sets `HIP_VISIBLE_DEVICES=0` on the app child only. Two serial passes on this host's 7900 XT (renderD128, 1002:744c, gfx1100) were 14 passed and 2 skipped, before the two nvOCDR skips were unregistered.

The pinned commands and configs name `build/host` and `/home/jonas/Dev/mainstream-474-amd`. `scripts/gpu-host-test-run.sh` links both to the checkout and build it runs.

CPU contract, from the repo root:

```sh
python3 -m unittest discover -s tests/apps/tao_app_suite -p test_contract.py
```

The observer preloads `tests/fixtures/tao_app_suite/libtao_app_suite_probe.so` into the host-built app, so the probe carries no RUNPATH and links only system GStreamer and libc. Rebuild it from the repo root with the host toolchain (not inside `nix develop`), then re-pin its SHA-256 in the manifest:

```sh
g++ -shared -fPIC -O2 -std=c++17 -ffile-prefix-map="$PWD"=. -Iincludes \
  $(pkg-config --cflags gstreamer-1.0) tests/apps/tao_app_suite/tao_probe.cpp \
  -o tests/fixtures/tao_app_suite/libtao_app_suite_probe.so \
  $(pkg-config --libs gstreamer-base-1.0 gstreamer-1.0) -ldl
```
