# Packet #1008 — function span tracing

**Issue:** #1008 · **Branch:** packet/1008 · **Effort:** L

Implement opt-in instrumentation of portable runtime C/C++ functions. Runtime environment controls recording depth and bounded event capacity. Preserve nested inclusive/self wall timings, thread identity, relocatable module offsets and explicit dropped-event counters. Disabled builds carry no hooks. Instrumented but disabled runs record nothing. CPU spans do not imply GPU execution timing. No synchronization may be added to GPU work.

Ownership: src/CMakeLists.txt (additive tracing integration), src/libs/trace/**, tests/libs/trace/**, tests/perf/function_trace/**, docs/dev-function-tracing.md, this packet. Consume earlier parity dependencies unchanged. No public seam/header changes. Tests first: disabled, nested duration/self, depth limit, concurrent thread roots, event cap. Local tests and compiler integration are the gate; independent cross-family review before merge. PR targets main; Closes #1008, Refs #55.
