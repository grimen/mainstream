# Packet 894 — Savant Kinesis sample with local KVS

Issue: https://github.com/grimen/mainstream/issues/894
Parent: #803

## Contract

Run the canonical `samples/aws_kinesis` application and its real KVS adapters on the RX 7900 XT against a local open-source-compatible Kinesis Video Streams simulator. No AWS account, fake Python module, application-source edit, process hook, or EOS-only acceptance. Kinesalite is not applicable because this sample uses Kinesis Video Streams, not Kinesis Data Streams.

## Ownership

- `docs/taskpackets/894-savant-kinesis-local.md`
- `docs/parity/SAVANT-APPS.md` (#894 evidence only)
- `tests/apps/issue_894/**`
- `tests/CMakeLists.txt` (#894 registration only)
- `tests/apps/issue_911/run_acceptance.py` (Kinesis dispatch only)
- `tests/apps/issue_911/output_oracle.py` (decode required image artifacts)
- `tests/apps/issue_911/test_source_contract.py` (Kinesis launcher registration)
- `tests/apps/issue_911/CMakeLists.txt` (#894 registration only)
- `tests/fixtures/issue_911/catalog.json` (#894 entry only)
- `examples/savant/libs/pykvssdk/pykvssdk/kvs_wrapper.cpp` (generic control-plane endpoint option)
- `examples/savant/libs/pykvssdk/pykvssdk/frame_buffer.cpp` (double-free fix)
- `patches/issue-894-kvs-local-endpoint.md`

## Local setup used on AMD

```sh
export KVS_SDK_BASE_DIR=/home/jonas/Dev/mainstream-kvs-sdk
export KVS_DEPS_DIR=/home/jonas/Dev/mainstream-kvs-deps
mkdir -p "$KVS_DEPS_DIR"
curl -fL "$(pacman -Sp log4cplus)" -o /tmp/log4cplus.pkg.tar.zst
tar -xf /tmp/log4cplus.pkg.tar.zst -C "$KVS_DEPS_DIR"
git clone --depth 1 --branch v3.4.1 \
  https://github.com/awslabs/amazon-kinesis-video-streams-producer-sdk-cpp.git \
  "$KVS_SDK_BASE_DIR"
cmake -S "$KVS_SDK_BASE_DIR" -B "$KVS_SDK_BASE_DIR/build" \
  -DBUILD_GSTREAMER_PLUGIN=OFF -DBUILD_DEPENDENCIES=OFF -DBUILD_JNI=OFF \
  -DCMAKE_INSTALL_PREFIX="$KVS_SDK_BASE_DIR/dist" \
  -DCMAKE_PREFIX_PATH="$KVS_DEPS_DIR/usr" \
  -DCMAKE_INCLUDE_PATH="$KVS_DEPS_DIR/usr/include" \
  -DCMAKE_LIBRARY_PATH="$KVS_DEPS_DIR/usr/lib" \
  "-DCMAKE_C_FLAGS=-D_GNU_SOURCE -Wno-error=int-conversion -Wno-error=incompatible-pointer-types" \
  -DCMAKE_CXX_FLAGS=-D_GNU_SOURCE
cmake --build "$KVS_SDK_BASE_DIR/build" -j2
cmake --install "$KVS_SDK_BASE_DIR/build"
```

The SDK's dependent shared libraries were copied from its build tree into `dist/lib`, matching Savant's Dockerfile. Savant's real `pykvssdk` wheel was built with `CPATH="$KVS_DEPS_DIR/usr/include"`, `LIBRARY_PATH="$KVS_SDK_BASE_DIR/dist/lib:$KVS_DEPS_DIR/usr/lib"`, and `-DKVS_SDK_BASE_DIR="$KVS_SDK_BASE_DIR"`. The consumer checkout is pinned at `c97c13029163fe83b6904b5a594d6d7f697bdcb8`; its code is added directly to `PYTHONPATH`. The Savant venv has `pymongo~=4.6.3`, current PyAV, imageio, and the wrapper's declared build requirements.

Register the focused tests with `PKG_CONFIG_PATH="$KVS_DEPS_DIR/usr/lib/pkgconfig"` and the two variables above, then run:

```sh
cmake -B build -S src -DISSUE_911_ENABLE_AMD=ON \
  -DPython3_EXECUTABLE=/home/jonas/Dev/mainstream-packet-911/.venv/bin/python
cmake --build build --target issue894_frame_buffer issue911_apps -j2
ctest --test-dir build --output-on-failure -R '^issue_894_'
/home/jonas/Dev/mainstream-packet-911/.venv/bin/python \
  tests/apps/issue_911/run_acceptance.py --variant aws_kinesis --build build --keep
```

## Verification

- Exercise CreateStream, DescribeStream, GetDataEndpoint, chunked PutMedia with ACKs, and streaming GetMedia.
- The stock exporter detects people, sends frames/metadata, and the stock importer retrieves them for the draw pipeline.
- Assert KVS media round-trip, Mongo metadata, person labels, and decoded JPEG output.
- Run the focused suite, lint, and boundary locally on AMD.

## Done

The unchanged sample and adapters pass locally, the branch contains only owned changes, and the PR contains `Closes #894` and `Refs #55`.
