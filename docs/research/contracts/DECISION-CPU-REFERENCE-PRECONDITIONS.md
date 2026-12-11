# Decision: CPU reference preconditions for the interface gate

**Status:** decided (A8). **Applies to:** `tests/perf/interface_regression`
(inventory, gate, fixtures) and `src/libs/nvdsgst_meta`.
**Rule set:** CLAUDE.md rule 6. NVIDIA DeepStream may be run as a black box to
measure it and to report output differences. Its behaviour never becomes the
expected result of a mainstream test. The open headers, Apache-2.0 call sites
and public docs define the contract. Where they are silent, the reference
cannot supply a valid workload, and the gate says so instead of timing it.

## 1. Batch copy (`nvds_batch_meta_copy_func`)

- **Contract:** `nvds_create_batch_meta(max_batch_size)` documents
  `max_batch_size` as "the maximum number of frames in the batch"
  (`includes/nvdsmeta.h:516-522`). MainStream stores it in
  `max_frames_in_batch` (`src/libs/nvds_meta/nvds_meta.c:279`). It sizes the
  copy from that field (`nvds_meta.c:905`).
- **Reference recipe:** the fixture sets `max_frames_in_batch` to the
  capacity it created, as Apache callers do when they rebuild a batch
  (`src/gst-plugins/gst-nvdsmetautils/video_metadata_serialization/video_metadata_serialization.cpp:505`).
  On MainStream this write does nothing. With it, the NVIDIA reference copy
  is a valid workload. The fixtures already do this
  (`tests/perf/interface_regression/gstmeta.c:65,78`, `audio.c:143,294`).
- **Latency (`nvds_measure_buffer_latency`):** valid with the mux latency entry
  that Apache `gstnvstreammux_pads.cpp` adds. No change.

## 2. `gst_buffer_get_nvds_meta` with several NvDsMeta groups

- **Contract:** `includes/gstnvdsmeta.h:36-37`: "Multiple groups of metadata
  may be attached by different elements. gst_buffer_get_nvds_meta() gets the
  last added NvDsMeta."
- **Change:** MainStream returned the first group (`gst_buffer_get_meta`). It
  now returns the last added (`src/libs/nvdsgst_meta/nvdsgst_meta.c`). The
  test in `tests/libs/nvdsgst_meta/test_nvdsgst_meta.c` (T2b) comes from the
  header sentence.
- **Reference:** the NVIDIA reference returned the first of two groups in the
  black-box run. That is reported as an output difference. The gate reports
  output differences and does not decide on them (`gate.py`). The timing
  workload may keep one group, so it times only the lookup.
- **AMD:** no effect. This is a walk over a list of a few entries.

## 3. Device-bound interfaces (GPU cohort, not CPU timing)

- **Object encoder** (`nvds_obj_enc_create_context`, `_process`, `_finish`,
  `_destroy_context`): the context takes a GPU id. See Apache
  `deepstream_test4_app.c:985-988` and `deepstream_image_meta_test.c:656-659`
  ("Takes GPU ID as a parameter"). All four are scope `gpu`.
- **NvDCF** (`nvmot_nvdcf`): `NvMOT_Init`, `NvMOT_DeInit`, `NvMOT_Process`,
  `NvMOT_RemoveStreams`, `NvMOT_RetrieveMiscData` and `NvMOT_UpdateParams`
  run a context on the compute target that `NvMOT_Query` reports. The query
  result `computeConfig` is the supported-target flag set
  (`includes/nvdstracker.h:80-85,422-423`). NvDCF reports `NVMOTCOMP_GPU`.
  These six are scope `gpu`. `NvMOT_Query` stays `cpu`. IOU stays `cpu`.

## 4. CPU interfaces without a valid reference (`no_reference`)

For these, no open header, Apache call site or public doc gives a recipe
under which the NVIDIA reference produces the documented result. They are
inventoried with scope `no_reference` and a reason. The gate lists them
(`no_reference` in the report and `NO-REFERENCE` lines). They are neither
timed nor passed, and they do not count as unmeasured. MainStream's own
contract tests for them are unchanged.

| Interface | Why |
|---|---|
| `nvds_remove_user_meta_from_roi` | The header says only "removes a user meta from an roi meta". No Apache code calls it. Producers free `roi_user_meta_list` with `g_list_free` (`gstnvdspreprocess.cpp:1358-1360`). The reference exits on a complete fixture (pool user meta, `frame_meta` set as in `gstnvdspreprocess.cpp:1625`, with or without callbacks). |
| `NvBufSurface2Raw`, `Raw2NvBufSurface` | The header says "of supported memory type" and lists none (`includes/nvbufsurface.h:881-915`). The reference reports success on `NVBUF_MEM_SYSTEM` without copying. MainStream copies for every type it allocates. A device-memory workload belongs to the GPU cohort. |
| `gst_nvquery_text_embedding_parse`, `_parse_request` | The header documents the outputs (`includes/gst-nvquery.h:238-262`). The reference returns success with NULL data or input. The constructor and setter stay timed. |
| `nvds_parse_alsasrc` | The reference does not set the configured `device` before comparison. MainStream sets it. |

A later documented recipe moves an interface back to `cpu`. To do that,
remove it from `NO_REFERENCE` in `inventory.py` and regenerate
`inventory.json`.

## 5. Goldens

The 26 additive `nvds_meta` exports (23 from `includes/nvds_audio_meta.h`, 3
from `includes/nvds_version.h`) are approved in
[DECISION-ABI-ORACLE-BOUNDARY.md](DECISION-ABI-ORACLE-BOUNDARY.md). That
change is on a separate branch.

## Consequence for archived evidence

`inventory.json` changed. Archived collections bound to the previous
inventory hash must be recollected before `gate.py` accepts them. This was
already required for the full current-source CPU rerun.
