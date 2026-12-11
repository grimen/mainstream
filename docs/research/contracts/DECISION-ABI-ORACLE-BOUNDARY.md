# Decision: ABI oracle surfaces and CMake boundary coverage

**Status:** decided (A8). **Applies to:** `tools/linker-oracle.sh`, `abi/*.sym`,
`tools/check-link-edges.py`. **Contract of record:**
[TEST-ABI-SPEC.md](../TEST-ABI-SPEC.md) section 2 and the T3/T4 rows.

## 1. Which exports are ABI, and who owns the goldens

An exported symbol is ABI, and belongs in `abi/<lib>.sym`, when it is in one
of the ABI namespaces `nvds_`, `Nv[A-Z]`, `gst_nv` or `provider_` and either:

- is declared in an open header under `includes/` (or a seam header), or
- is a hidden cross-component API with an Apache-2.0 call site
  (`src/libs/gst_helper/HIDDEN-API.md`), or
- is called across our own libraries (for example `nvinfer` calling a provider
  entry point declared in a private provider header).

TEST-ABI-SPEC section 2 allows additions in a minor release and forbids
removals. Golden changes need an A8-approved `abi-bump`. This record is that
approval for the following additions. Nothing was removed.

| Golden | Added | Declared in |
|---|---|---|
| `nvds_meta.sym` | 23 audio batch/frame metadata functions | `includes/nvds_audio_meta.h` |
| `nvds_meta.sym` | `nvds_version`, `nvds_version_print`, `nvds_dependencies_version_print` | `includes/nvds_version.h` (called by `deepstream_app_main.c:640-648`) |
| `gst_helper.sym` | 13 `gst_nvevent_*` | `includes/gst-nvevent.h` |
| `gst_helper.sym` | 26 `gst_nvquery_*` | `includes/gst-nvquery.h` |
| `gst_helper.sym` | 30 `gst_nvquery_*` | `includes/gst-nvquery-internal.h` |
| `provider_migraphx.sym` | `provider_set_int8_calibration` | `src/libs/infer/providers/migraphx/int8_calib.h`, called by `src/libs/gstelements/nvinfer/nvinfer_engine.c:2962` |

The owner of a golden is the owner of the library that exports it. A pull
request that adds a header-declared export updates the golden in the same
change and names the header. A pull request that adds a `provider_` export
that is not cross-library API is rejected.

**Migration note:** callers see only additions. The provider test counter
was renamed (section 2); only test programs referenced it.

## 2. Private test counters

Test-only observability counters are not ABI. They:

- use the `mainstream_test_` prefix. They never use `provider_`, `nvds_`,
  `Nv*` or `gst_nv*`.
- are declared only in private headers, with a comment marking them test-only.
- do not go into any golden. The oracle's namespace filter does not match them,
  so a counter cannot make a golden change.

Applied now: `provider_int8_calibration_samples_used` becomes
`mainstream_test_int8_calibration_samples_used`. The optimisation-stack
counters `provider_migraphx_model_digest_reads` and
`provider_migraphx_output_name_reads` must land as
`mainstream_test_migraphx_model_digest_reads` and
`mainstream_test_migraphx_output_name_reads`. A `provider_*` name would
make the oracle fail, and it should.

## 3. Oracle namespace filter

The filter is `^(nvds_|Nv[A-Z]|gst_nv|provider_)`. The earlier `gst_nvds`
filter dropped the `gst_nvmessage_*` names that `gst_helper.sym` lists, so
the oracle reported them as missing. It also hid every `gst_nvevent_*` and
`gst_nvquery_*` export from comparison. Widening to `gst_nv` covers all four
`gst_nv*` families.

## 4. Boundary guard over the native CMake tree

The guard used to scan only `Makefile` and `*.cmake` under `src/libs`, so it
reported "0 build files" on the CMake tree. It now:

1. Scans `src/CMakeLists.txt` and every `CMakeLists.txt` and `*.cmake` under
   the directories that its literal `add_subdirectory()` calls name. Comments
   are ignored, because they name the libraries we replace. A `-l<closed>`
   flag or a literal `lib<closed>.so` is a violation. Linking a clean-room
   target of the same name (for example `nvds_meta`) is not. The upstream
   `src/service-maker` CMake tree is not part of the native build, so it is
   not scanned.
2. With `--build-dir`, checks every generated link command (`build.ninja`
   `LINK_LIBRARIES`, Makefile-generator `link.txt`). A closed-set library
   name is allowed only as a file inside that build tree, meaning a
   source-built replacement. Both the real path and the recorded
   `CMAKE_CACHEFILE_DIR` count, so container builds work. A `-l<closed>`
   search-path link is always a violation.
3. Refuses to pass (exit 2) on an empty scan or a build dir with no link
   commands. An empty scan is not evidence.

`just boundary` passes `--build-dir build`. CTest `boundary_tools_contract`
runs the oracle and the guard on the configured build tree.
