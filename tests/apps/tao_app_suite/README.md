# TAO app suite

Fifteen named TAO paths plus `tao_app_suite_contract`. The hashed app sources stay the upstream files. nvOCDR (`c_nvocdr`, `py_nvocdr`) is the only skip: the open backend is absent, and the runner returns 77.

`tests/fixtures/tao_app_suite/manifest.json` pins media, models, configs, the observer, the probe, and the expected box, label, mask coverage, plate, or pose class. A model that fails to compile is fixed in the generator and re-pinned before a counting run. The two counting passes do not rebuild those inputs.

AMD acceptance:

```sh
env -u HIP_VISIBLE_DEVICES TAO474_AMD_ACCEPT=1 \
  ctest --test-dir build/host -R '^tao_app_suite_' -j1 --output-on-failure
```

Without `TAO474_AMD_ACCEPT=1` every app test skips. The observer sets `HIP_VISIBLE_DEVICES=0` on the app child only. Two serial passes on this host's 7900 XT (renderD128, 1002:744c, gfx1100) were 14 passed and 2 skipped.

CPU contract, from the repo root:

```sh
python3 -m unittest discover -s tests/apps/tao_app_suite -p test_contract.py
```
