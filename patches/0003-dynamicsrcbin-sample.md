# 0003 — exercise generated files with the dynamicsrcbin sample

Owner: issue #435. Class B: upstream sample app change.

The sample had a fixed `/opt/nvidia` clip path and queued the same source IDs twice.
Its file-change callback also inserted an unlinked filesrc/parsebin branch, while
mainstream's nvdsdynamicsrcbin manages its own child source. Accept positional
clip paths, queue each source once, and report the active path from the bin's
custom stream-start event. With no arguments, the original sample path remains
the default. The upstream Makefile remains unchanged and is used by CTest.

In-file notices are in the sample C source and README. The replayable diff is
`0003-dynamicsrcbin-sample.patch`.
