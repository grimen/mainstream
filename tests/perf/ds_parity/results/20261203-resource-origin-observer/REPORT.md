# Resource observer origin coverage

Diagnostic harness revision `31629668`; the frozen AMD runtime stays `90810df3`.
This update is not a throughput or resource-bound result.

The creation-only observer counts successful, non-null surface creation requests
and requested batch slots. It does not retain surface objects or interpose
`NvBufSurfaceDestroy`; live surface ownership remains unmeasured. Public pool
calls retain their exact return values and are split by caller module into
`gstnvmultistream.so`, other modules and unknown callers. Attribution describes
the module in the frozen single-mux/no-demux graph, not universal function-level
coverage.

Tests were added before implementation. The saved red runs reject absent scope
and conservation fields. An initial implementation also exposed a nested-alias
forwarding failure in a locally loaded module. Resolving the nested alias in
the outer API's module fixes that failure without replacing opaque release
callbacks. The two-module fixtures independently check original returns, failed
creation, successful request/slot totals, release callbacks invoked outside the
originating module, and successful/exhausted/flushing pool outcomes.

All 53 harness tests pass in the isolated container using public compiler and
GStreamer libraries, with no GPU exposure or vendor SDK linkage. Host tests
pass with five dependency skips; focused malformed-counter cases also reject
invalid evidence without raising exceptions. Ruff, C formatting and diff checks
pass.

Only the waiting resource and metadata controllers were replaced; their saved
PID/birth records and reasons are retained. The final pipeline and provider
measurements continue unchanged. Native compilation is queued after those jobs,
followed by compatibility, overhead, five-cell resource/loop and 900-second N16
checks. Native coverage and resource acceptance remain pending.

The archive preserves CPU red/green logs, the exact source package, queued
drivers and controller records. Every compressed member was decompressed and
verified against its original digest and size in `FILES.json`.
