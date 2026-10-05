# Issue 462 parallel inference contract harness

This harness verifies the packet's observable contract without changing the
upstream sample. The verifier requires every expected source/component pair on
at least three distinct frames, rejects metadata on unselected sources, requires
distinct `unique_component_id` values where branches overlap, and requires EOS.
It also requires exactly one `OUTPUT nvosd0` marker.

The output identity follows the sample topology: the app builds one processing
instance (`instance_bins[0]`), obtains the sink pad of that instance's OSD, and
the shared OSD builder names the element `nvosd0`. `verify_sample_topology.sh`
guards those open-source call sites. The metadata tap attaches to every distinct
matching `nvosd0:sink` pad. If the topology ever produces a second matching pad,
the trace records it and the contract fails instead of silently ignoring it.

## CPU-only contract tests

The checked-in traces, `input-seed.txt`, and tiny identity ONNX files are
deterministic CPU provenance fixtures. They test parsing, hashing, routing,
frame coverage, output selection, and refusal behavior. They cannot be used as
AMD, GPU, inference, performance, model-accuracy, or zero-copy evidence.

Each contract pins every config, model fixture, and input fixture with an exact
path and SHA-256. Provenance and routing use exact integer comparison
(`atol=0`, `rtol=0`). Run the standalone project with Ninja:

```sh
cmake -S tests/apps/issue_462 -B build/issue_462 -G Ninja
cmake --build build/issue_462
ctest --test-dir build/issue_462 --output-on-failure
```

The directory is also safe for A0 to include with `add_subdirectory`: it only
declares its own project and includes CTest when configured as the top-level
source, and registers tests only when the parent enables `BUILD_TESTING`.

## Deferred hardware acceptance

The optional `issue_462_metadata_tap` observes the unmodified app at the merged
OSD sink by interposing `gst_pad_add_probe`. It is disabled by default. A prepared
hardware environment builds it with `-DISSUE_462_BUILD_METADATA_TAP=ON`,
`-DDEEPSTREAM_INCLUDE_DIR=...`, and `-DDEEPSTREAM_LIBRARY_DIR=...`.

Hardware acceptance requires a realized `mode=hardware` contract. Start from
`client.hardware.contract.tsv.example` or
`server.hardware.contract.tsv.example`, fetch the exact models named by the
shipped configs, and replace every invalid `REPLACE_WITH_64_HEX_SHA256` token
with the measured hash. Every transitive app, source-list, inference, metamux,
and Triton model config must also appear as a hashed `config` row. This includes
enabled tracker and nested secondary-GIE configs and their two Triton models;
disabled sections are excluded. The client
model rows must equal the enabled GIEs' `onnx-file` references. To prove the
pinned ONNX was consumed, client preflight rejects a pre-existing configured
`model-engine-file`; after the run the manifest requires and hashes the engine
generated at that exact path. Server model rows
must equal `model_name` plus the repository's `default_model_filename`; the
server template therefore names the TensorRT plan files that Triton actually
loads. Unrelated files and all `tests/fixtures/issue_462` or synthetic assets
are rejected in hardware mode. The model and input rows have this exact schema:

```text
model<TAB>component-id<TAB>name<TAB>path<TAB>sha256<TAB>dims<TAB>seed<TAB>atol<TAB>rtol
input<TAB>name<TAB>path<TAB>sha256<TAB>minimum-sources<TAB>seed
```

Relative paths resolve below `ASSET_ROOT`; absolute input paths are accepted and
hashed directly. `verify_hardware_binding.py` also checks the input path against
the enabled source CSV, requires the exact integration base
`e20c5fd95881920b7ac7a897404b450a952041b0`, and verifies immutable Git tree IDs
plus a clean tracked/untracked state for the shipped apps and configs. Validate
the completed contract before any device run:

```sh
tests/apps/issue_462/verify_contract_assets.sh /tmp/client.hardware.contract.tsv "$PWD"
tests/apps/issue_462/verify_hardware_binding.py \
  /tmp/client.hardware.contract.tsv "$PWD" \
  "$PWD/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml" \
  "$PWD"
```

Then an authorized hardware operator can invoke the guarded runner:

```sh
MAINSTREAM_ISSUE_462_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE \
tests/apps/issue_462/run_hardware_acceptance.sh \
  tritonclient /path/to/deepstream-parallel-infer \
  "$PWD/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml" \
  /tmp/client.hardware.contract.tsv "$PWD" \
  /path/to/libissue_462_metadata_tap.so \
  "$PWD/build/issue_462/issue_462_contract_verify"
```

The runner creates an unpredictable fresh results directory, or refuses an
already existing `ISSUE_462_RESULTS_DIR`. It records the exact shell command;
hashes of the app, contract, selected config, tap, verifier, log, and trace;
the expected Git base/tree identities; tool-observed AMD PCI identity; complete
`gst-inspect-1.0` plugin reports and hashes; and tap-observed negotiated caps,
buffer allocator/memory information, OSD plugin identity, and `gpu-id` property.
For each required report it also parses the tool-reported `Filename`, requires
the expected readable plugin library, records its canonical path and SHA-256,
and rejects a tap-observed factory/plugin name absent from those binary
attestations.
The manifest copies values from those generated artifacts and never accepts
operator-authored identity/caps/plugin strings. Missing runtime observations,
`mode=fixture`, unrelated models, source drift, pipeline errors, missing EOS,
wrong output count, or insufficient frame provenance fail acceptance. This
CPU-only draft has not executed that path.
