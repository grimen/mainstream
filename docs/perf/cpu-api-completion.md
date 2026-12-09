# CPU API completion and memory stability — #1015

This packet extends #1010/#1014. It completes the CPU metadata and helper APIs declared in the public headers, adds paired CPU and memory workloads for them to the interface harness, and keeps the harness's measurement rules: identical client binaries on both sides, three discarded and eleven alternating measured process pairs, 250 ms CPU warm-up, clock-pair overhead subtracted where a client uses serial timing (`docs/perf/cpu-interface-fixes.md`), and unchanged thresholds (average slowdown >=5% warns, >=10% fails). Invalid reference calls and unmeasured interfaces stay visible in the report; NVIDIA output digests are report-only.

## Status of the evidence

No timing or memory evidence is committed for this packet. The cohorts recorded during development (R3 to R32 and the consolidated "current" table) were removed before merge, for two reasons: their samples included a map of NVIDIA library exports, which the clean-room rule forbids committing, and every one of them predates the merged timer design and the review corrections below. No numbers from them are quoted here. A fresh paired run on the NVIDIA host, CPU and memory, is required before any interface in the changed families (metadata, audio metadata, GStreamer metadata, helper events, queries and messages, buffer pool, SEI, YAML, IOU) is called at parity or faster.

## Implementation

Each behaviour below rests on a public header, an Apache call site or a repo contract document. NVIDIA DeepStream was only run as a black-box timing and output reference.

- Implement the 23 audio metadata APIs declared in `includes/nvds_audio_meta.h`, with separate audio frame layouts, classifier/label deep copies and user-data copy/release callbacks (META-MODEL section 2).
- Deep-copy classifier and object children at their single-record API boundary, as `includes/nvdsmeta.h` documents both copies as deep copies; remove duplicate child copying from enclosing list/frame helpers.
- Set `NvMOTTrackedObjBatch` entry validity for each processed frame (`includes/nvdstracker.h`: `valid` "is true if this entry in the batch is valid").
- Supply the C++ SEI add/get entry points declared in `includes/gstnvdsseimeta.h` alongside the C implementations.
- Implement the host control queries and stream-segment events declared in `includes/gst-nvquery.h`, `includes/gst-nvquery-internal.h` and `includes/gst-nvevent.h`. Compile the existing Apache custom-event/message sources unchanged into the native helper DSO.
- Provide the library names that SDK consumers link against as aliases of the native helpers: `libgstnvcustomhelper.so` (Apache `src/gst-utils/gstnvcustomhelper/Makefile`, `src/gst-plugins/gst-nvurisrcbin/Makefile`) and `libnvdsbufferpool.so` for `includes/gstnvdsbufferpool.h` (`docs/research/contracts/README.md`).
- Preserve URI values when resolving YAML filesystem paths.
- Declare the metadata bridge's GStreamer video dependency explicitly; verify the production helper and SEI/plugin targets together in `tests/perf/interface_regression/integration`.
- Display meta removal keeps its pool list node in the record's `reserved` words, which the header marks "For internal use"; copying preserves the destination's words, and records without the tag fall back to a list search.

The added drivers cover the query, codec/ROI/OSD/stream-message, buffer-pool and MainStream extension APIs. They cache public function pointers outside timing, validate payload values after timing against header-derived expectations, and clean up fixture-owned objects. The API inventory is unchanged; adding a workload does not reclassify an interface or turn an invalid reference into a pass.

## Reference observations

These are black-box output differences seen while running NVIDIA's libraries. They are reported only; none of them is an expected result of a MainStream test, and no MainStream behaviour was changed to match them.

- Text embedding query request/response parsing on the NVIDIA image returned success with NULL request input/response data; image embedding equivalents succeeded. The client's payload checks stay as the header describes them, so those reference rows are invalid.
- NVIDIA ALSA YAML parsing returned unstable device-string bytes on the common CPU property sink, so that reference row is invalid until a valid fixture exists.
- NVIDIA's YAML parser warns that `caps` (multifilesrc), `sensor-id-list` (multiurisrcbin), `preset-level`/`insert-sps-pps` (encoders) and `enable-batch-process` (tracker) are unknown keys. The primary timing configurations avoid them; the extended configurations remain in the client (`smoke.py --yaml-extended`, recorded as `PERF_YAML_EXTENDED`). Every output property stays in the reported digest.
- SYSTEM raw-plane transfers on the reference returned success without copying bytes. The client's byte checks stay enabled, so those reference rows are invalid.
- ROI user removal, NvDCF context/work methods and object encoding still need valid reference workloads or a CPU eligibility decision; they stay unmeasured.
- `nvds_get_current_utc_time` and `nvds_bin_bus_handler` are MainStream extension exports with no public NVIDIA declaration, so they have no reference row.

## Memory measurement contract

The optional `--memory` client mode uses the same built binaries and semantic checks. Each process performs 256 warm-up lifecycles, followed by ten epochs of 2,048 complete setup/call/check/cleanup lifecycles by default. Three separate processes per runtime alternate reference/candidate order on the same recorded CPU. It records glibc live heap plus mmap allocations (`mallinfo2.uordblks + hblkhd`) and Linux resident pages at eleven boundaries. Tracker context lifecycle profiles use 64 cycles per epoch because full recreation is expensive; long-lived tracker profiles separately exercise 20,480 frames/reconfigurations. These counts apply identically to both runtimes and are recorded.

A growth decision uses the final six samples. Live-heap growth fails when it exceeds 64 KiB, exceeds four bytes per lifecycle in the linear fit, has R² >=0.9, and has at least two increasing intervals. Resident growth uses a 1 MiB allowance and 64 bytes per lifecycle with the same fit/interval conditions. A single bounded allocation or an early allocator-retention plateau does not establish sustained growth. Final median footprints and candidate-minus-reference differences are informational; there is no 5%/10% footprint ratio gate. Candidate growth fails the case; a growing reference with a bounded candidate invalidates the comparison baseline.

The sampler is tested using controlled retained allocations, freed after sampling, and bounded allocation/free cycles. Its own allocator-sampling executable deliberately disables sanitizer allocation replacement; the runtime ownership tests remain instrumented. Running memory collection under a replacement allocator is not valid glibc-heap evidence.

Memory collection requires completed, audited CPU evidence. It verifies source, client and loaded-module hashes before and after the run. Only matched, valid CPU workloads are eligible; missing or invalid cases stay listed as unmeasured. Raw profiles and logs are hashed, and the audit recomputes growth decisions and footprint summaries. A finite lifecycle window cannot prove absence of all leaks, especially small, episodic or time-triggered growth; sanitizer checks complement these measurements.

## Sampling controls

Constant type/info getters, short read-only predicates and borrowed-pointer getters make 256 typed calls per prepared fixture (`READ_ONLY_REPEATS`); state-changing APIs keep one call per fixture. A predeclared list of noisy interfaces gets 201 paired observations instead of eleven (`LONG_OBSERVATIONS`), and expensive IOU fixtures are capped at 256 prepared calls (`FAMILY_BATCH_LIMITS`). The controls are whitelisted constants in `sampling.py`/`sampling.h`, apply identically to both runtimes, are recorded in each collection, and the auditor rejects a record that declares other values. Collection runs with `G_DEBUG=fatal-criticals`, and a log with a GLib critical is rejected. These controls change precision, never the mean, the samples kept or the thresholds.

## Review follow-up: semantics and open measurements

These points changed or were clarified after independent review. No timing evidence covers them; see "Status of the evidence".

**Pool records are reset when they are returned, not when they are acquired.** Every record on a pool's free list has been cleared by its release path, and preallocated and newly grown records are allocated zeroed, so a well-behaved caller always acquires a zeroed record. The cost of this choice: a caller that keeps a pointer to a metadata record after removing it and writes through that stale pointer now leaves that data in the record the next acquirer receives. Before this packet such writes were scrubbed again at acquire. Writing to a removed record was never valid, but it used to be harmless.

**Child-pool preallocation is unmeasured at realistic batch sizes.** `nvds_create_batch_meta` reserves `MIN(max_batch_size, 16)` records in each of the object, classifier, user and label pools. The metadata fixtures create batches of size 2 and 4 (`tests/perf/interface_regression/metadata.c`). At batch size 16 and above this is 64 extra zeroed allocations plus their list nodes for every batch meta, whether or not children are ever attached, and a batch meta is created for every muxed buffer. Create/destroy has not been measured at batch sizes 16 to 64. Until it has, the reservation is not established as a gain at realistic batch sizes; measure those sizes against the reference before treating it as settled, and reduce or drop the reservation if they regress.

**`nvds_copy_classifier_meta` and `nvds_copy_obj_meta` copy their children.** The header documents both as deep copies. The classifier copy appends a copy of every label (with its own heap label string) to the destination; the object copy appends copies of the classifier chain and the object user metas. Children are acquired from the destination's batch, so a caller must not copy those lists again afterwards: that would duplicate them. A destination that belongs to no batch (`base_meta.batch_meta` is NULL) has no pools; it receives the record's fields and owned text/mask data only and keeps its own child lists, as before this packet. The audio mux batch-meta copy relied on the earlier field-only behaviour and copied the labels a second time; it now relies on the deep copy.

**A display meta that the batch does not track still has its text released.** Removing or clearing a display meta whose record is not in that batch's display pool frees and clears its text strings and leaves the record itself alone.

**`gst_nvevent_parse_stream_segment` returns the event's own segment.** The pointer is valid for the lifetime of the event and must not be freed. The Apache stream demux passes it to `gst_event_new_segment()` without releasing it. The interface benchmark releases a parsed segment only when it is not the event's own value, so it remains correct against a library that hands out a copy.

**Structure access depends on the GStreamer release.** The query, event and message helpers intern their structure and field names as quarks. GStreamer 1.26 deprecates the quark structure calls and resolves each quark through the process-wide table, so from 1.26 on the helper uses the name-based calls instead; older releases keep the quark calls. A timing comparison therefore depends on the GStreamer release of the host it runs on.

**The buffer-pool type getter is the one `G_DEFINE_TYPE` generates.** An additional cached getter was removed: the generated getter already takes one atomic load on its hot path.

**One-time registration caches never store zero.** If registering the `NvDsMeta` or `GstVideoSEIMeta` type or info fails, the name is looked up again (another module's copy of the same code may have registered it in between); if that also fails the process aborts with a message instead of leaving later callers blocked.

**YAML path values.** Only `scheme://` values are treated as URIs and left unchanged. A relative file name that merely contains a colon is resolved against the config file's directory.

## Open contract questions

- **`gst_nvquery_stream_caps_parse` before a response.** It returns the query's own structure (borrowed, not a copy) and succeeds for any stream-caps query, including one whose caps have not been set yet. `includes/gst-nvquery-internal.h` declares the function without documenting ownership or the unset case, and the only Apache user (`gst-nvmultistream2/gstnvstreammux.cpp`) calls the stream-id parser and the setter, not this one. This is the simplest behaviour consistent with the declaration; the owner should confirm it.
- **Pool clearing on release.** META-MODEL section 2.1 describes clear-on-release for display metas only; this packet clears every pool's records on release (see above). The contract text needs the same wording for all pools.
