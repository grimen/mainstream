# IOU wrapper component timing

Twelve local CPU observations isolate the tracker-mask correction. Only
`gstnvtracker.cpp` changes between clean-main `4cdc3522` and optimized `cb5ba648`;
the IOU backend, metadata and event implementations have identical hashes. The
optimized wrapper matches the frozen AMD runtime's source.

Each process uses one source, twenty non-overlapping detections, 960×544 tracker
dimensions and 1,024 target slots. One warm-up frame precedes three measured
frames. Each source version runs three times with and without observation,
alternating order. All sixty measured detections in each run acquire tracking
IDs and correct bounding boxes.

| Observed component, median per frame | Before | After |
| --- | ---: | ---: |
| Wrapper preparation | 504.825 ms | 0.177 ms |
| `NvMOT_Process` | 0.0107 ms | 0.0107 ms |
| Output attachment and temporary cleanup | 88.751 ms | 0.00154 ms |
| Observer scan/clock interval | 0.00188 ms | 0.00207 ms |
| Public output mask capacity | 2,139,095,040 bytes | 0 bytes |

Without observation, total wrapper time has disjoint ranges:
629.00–715.74 ms before and 0.173–0.236 ms after. Within each source version,
plain and observed total-time ranges overlap. The observer interval is counted
separately; this does not establish zero observer overhead.

Mask bytes are the sum of non-null public output slots' `allocatedSize`, in
float bytes, immediately before the real callback. This is capacity, not an RSS
or allocator-ownership measurement. The trailing phase includes vector
destruction as well as output attachment.

The diagnostic compiles the recorded open wrapper into a separate executable,
replaces its callback only after normal initialization, and restores it before
shutdown. No production source, interface or frozen timed graph is changed.
It links public GStreamer/GLib and the project's open object files, with no
vendor implementation library. Contract tests preserve arguments, statuses,
outputs and masks, and reject reversed or missing timing boundaries. All 57
harness tests pass in the isolated container.

Raw source snapshots, commands, compiler/CPU identity, logs, hashes and detailed
run spread are in `evidence.tar.zst`; every member was decompressed and verified.
These are local CPU component measurements, not AMD GPU or pipeline FPS
acceptance. A native AMD-host repeat is queued after all timed workloads.
