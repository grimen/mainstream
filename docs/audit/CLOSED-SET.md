# CLOSED-SET.md — Proprietary (EULA) Component Manifest

**Audit:** Phase 0 EULA boundary audit · 2026-09-16
**Evidence:** local extraction of official release assets, hashes below. The debs were **listed only** (never installed, never linked, no code extracted into any deliverable).

## Evidence artifacts

| Artifact | SHA-256 | Source |
|---|---|---|
| `deepstream-binaries-x86_9.1.1_amd64.deb` (319.8 MB) | `ede74d1515606dce3cdaf9785e65e49d1a88d15f932716c14518bc0742cd14b6` | github.com/NVIDIA/DeepStream release v9.1.0 |
| `deepstream-9.1_9.1.1-1_amd64.deb` (1064.3 MB) | `c1b16507795252ff3f359b843271b96168147da491d857fce90c00266e2749e7` | same |
| Full file manifests | `evidence/closed-set-full-manifest.txt` (binaries deb), `evidence/full-sdk-manifest.txt` (SDK deb) | `ar x` + `tar -tf` |

## NVIDIA-closed shared libraries (no source in Apache-2.0 monorepo)

### v1-critical (clean-room targets — see CLEANROOM.md)

| Library | Size | Linkers | Role |
|---|---|---|---|
| `libnvds_meta.so` | 54.9 KB | ~79 | NvDsBatchMeta/FrameMeta/ObjectMeta pools & lists (API: open `includes/nvdsmeta.h`) |
| `libnvdsgst_meta.so` | 32.9 KB | ~78 | GstBuffer ↔ NvDs meta attach/extract (API: open `includes/gstnvdsmeta.h`) |
| `libnvdsgst_helper.so` | 38.7 KB | ~67 | GStreamer element helper utilities (API: open `includes/nvdsgstutils.h`) |
| `libnvbufsurface.so` | 54.8 KB | ~34 | NvBufSurface API impl (API: open `includes/nvbufsurface.h`) |
| `libnvbufsurftransform.so` | 16,155.5 KB | ~27 | Surface transforms (convert/scale/rotate/composite) — CUDA kernel library |
| `libnvbuf_fdmap.so` | small | few | fd ↔ surface mapping |
| `libnvdsbufferpool.so` | 22.4 KB | ~9 | NvDs GstBufferPool |
| `libnvdsgst_bufferpool.so` | small | few | buffer pool base class |
| `libnvdsgst_inferbase.so` | 452.8 KB | 3 | shared inference element base (nvinfer/nvinferserver/triton) |
| `libnvds_inferutils.so` | 139.1 KB | ~6 | inference utilities |
| `libnvds_utils.so` | 21.1 KB | ~9 | misc helpers (open `includes/nvds_utils.h`). **Correction 2026-09-18:** latency shared-mem family is open in fork's nvds_rest_server → ported, not clean-room |
| `libnvds_logger.so` | 15.5 KB | ~12 | logging shim (open header) |
| `libnvds_mem_allocator.so` | small | few | `INvDsAllocator` impl |
| `libnvds_yml_parser.so` | 567.9 KB | apps | YAML app-config parser (deferrable) |

### v1-critical closed GStreamer elements

| Plugin | Size | Provides |
|---|---|---|
| `libgstnvvideoconvert.so` | 123.4 KB | `nvvideoconvert` (referenced-only in open tree — never implemented) |
| `libgstnvvideo4linux2.so` | 362.4 KB | `nvv4l2decoder`, `nvv4l2h264enc/h265enc` (+ `libnvv4l2.so`, `libcuvidv4l2.so` backing) |
| `libgstnvbufsurfacewrite.so`, `libgstnvunixfd.so` | small | aux sink/fd elements |

### Closed but replaced by open components (no clean-room needed)

| Library | Replacement strategy |
|---|---|
| `libnvds_nvmultiobjecttracker.so` (5.4 MB) | Open trackers under NvMOT ABI (IOU/SORT/ByteTrack) — `src/utils/nvmultiobjecttracker/` ships only `model/` configs |
| `libnvds_batch_jpegenc.so` | Clean-room `src/libs/obj_encode/` exports the public object-encoder ABI, selects VA JPEG encode where available, and falls back to libjpeg-turbo. VA/DMABUF/HIP input and generated-clip metadata were validated on RX 7900 XT. #429 |
| `libnvds_nvmotmetafuser.so` | defer |

### Closed, OUT of v1 scope (specialty stacks — excluded from compatibility claims)

3D/LiDAR/v2x (`libnvds_3d_*`, `lidar*`, `sparse4d`, `aigshelper`, `tensor`), audio (`audio_allocator`, `audiotransform`, `msgconv_audio`, `nvdsgst_audio`), optical flow (`opticalflow_dgpu`, `of`, `ofvisual`), VPI (`nvvpi`), Triton filter (`tritoninferfilter`), `dewarper` core (`libnvds_dewarper.so`; the *element* `libnvdsgst_dewarper.so` is open), `nmos`, `ucx`, `xfer`, `nvblender`, `multistreamtiler`, `frameselector`, `modelmux`, `segvisual`, `deepstream_bins`, `infereval`, `visionencoder`, `jpeg`/`lljpeg`/`batch_jpegenc`, `cudaimage`, `stats`, `nvtxhelper`, `csvparser`, `vpicanmatch`, `eglglessink`, `nvvideosinks`, `libnvdsgst_multistream_legacy.a` (superseded by open multistream2).

`inferaudio` remains NVIDIA-closed; `src/libs/gstelements/nvinferaudio/` is a
partial clean-room replacement (#430). Host mel, MIGraphX execution, and audio
classification metadata were exercised end to end with both unmodified sample
programs and an exported public SONYC-trained checkpoint on RX 7900 XT. The
original NVIDIA 31-class model is not shipped in this repository, so exact
model-output parity remains unverified.

## Third-party open-source libs shipped as binaries (NOT NVIDIA-closed — build from upstream)

`libopentelemetry_*` (Apache-2.0), `libprometheus-cpp` (MIT), `libcivetweb` (MIT), `libiothub_client` (Azure IoT SDK, MIT), `libv4l2`/`libv4lconvert` (LGPL, v4l-utils). Several are built by the repo's own `scripts/install_opensource_deps.sh`.

## Diff false-positive caveats

The closed list derives from (full-SDK libs) − (Makefile `TARGET_LIB` grep). At least two entries are **likely false positives with sources in-tree** (variable-name parsing gaps): `libgstnvcustomhelper.so` (`src/gst-utils/gstnvcustomhelper`), `libnvds_service_maker.so` (`src/service-maker/`). Final confirmation deferred to the CUDA-host reference build (Phase 0 baseline item).
