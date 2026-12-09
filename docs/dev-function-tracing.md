# Function span tracing

On Linux with GCC C/C++, configure a separate profiling build with `cmake -S src -B build/trace -DMAINSTREAM_TRACE_FUNCTIONS=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo`, then build normally. The default option is OFF: normal builds contain no compiler hooks. The option instruments functions compiled as C/C++ in runtime subdirectories, including apps, provider wrappers and portable GStreamer components. It does not instrument HIP kernels, external dependencies or code built outside this CMake tree. The test tree is part of this CMake tree: in a profiling build every test executable, mock and helper library under `tests/` is instrumented too and gains a dependency on `libmainstream_function_trace.so`, which is what lets a test binary serve as a traced host. The tests that inspect link dependencies today only require a named library or reject closed NVIDIA libraries, so the extra dependency does not trip them, but the suite as a whole is not verified in this configuration. Use a normal build as the test gate. Keep the unstripped executable and shared objects for symbolization. This is diagnostic instrumentation and perturbs timings; compare production throughput using a normal build.

Run the instrumented app with:

```sh
MAINSTREAM_TRACE_FILE=/tmp/mainstream-spans MAINSTREAM_TRACE_DEPTH=8 \
MAINSTREAM_TRACE_MAX_EVENTS=1000000 build/trace/apps/mainstream-app/deepstream-app -c app.txt
```

That works because `deepstream-app` from the profiling build links the trace library at startup. A host that was not built by this profiling build, such as `gst-launch-1.0`, `gst-inspect-1.0` or `python3`, loads the instrumented plugins and extension modules with `dlopen`. The C library exports its own no-op `__cyg_profile_func_enter` and `__cyg_profile_func_exit`, and the dynamic linker finds those before the trace library that the plugin depends on. The hooks then do nothing, and the run still writes a trace file that holds a summary and no spans. Preload the trace library in such hosts so its hooks are found first:

```sh
LD_PRELOAD=$PWD/build/trace/libs/trace/libmainstream_function_trace.so \
MAINSTREAM_TRACE_FILE=/tmp/mainstream-spans MAINSTREAM_TRACE_DEPTH=8 \
GST_PLUGIN_PATH=... gst-launch-1.0 ...
```

The environment is inherited, so every process the host starts (for example the GStreamer plugin scanner) writes its own `PID` file; pass the report the files of the processes you want. The report marks a trace file without spans as incomplete and names it in `empty_traces`: treat that as a sign of a missing preload, not as proof that no instrumented code ran.

The runtime writes `/tmp/mainstream-spans.PID.jsonl` at normal process exit, without overwriting an existing file. Parent directories must exist. Depth starts at one for each instrumented thread root; descendants below the selected depth are omitted, but their time is still excluded from their recorded parent's self time. Depth limits output; deeper instrumented descendants still incur hook/timekeeping overhead to preserve self-time accounting. The depth setting is 1–128 (default 16); zero disables recording. Missing FILE also disables recording. Invalid numeric controls disable recording. Controls are read once at startup, not changed mid-span. Even disabled instrumented builds incur hook calls; only an OFF build removes their cost.

Event storage is preallocated, shared across threads and capped at MAX_EVENTS (default one million, maximum ten million). On this 64-bit build each event occupies 48 bytes; allocation failure disables tracing. Once full, later completed spans are dropped, counted in the final summary. A span is stored when its function returns, so the buffer keeps the spans that finished first. A capped trace therefore loses the enclosing spans: `main`, the thread roots and every long-running function around the steady state return last and are the ones dropped, and the retained spans have no parents in the timeline. Raise MAX_EVENTS or lower the depth until `dropped` is zero when the outer frames matter. Recording uses a mutex when appending completed spans. A thread tracks up to 1024 nested function calls; overflow marks the trace incomplete. Abrupt termination does not flush. Fork children disable the inherited collector; use exec to start a new one. Shut down worker threads before normal process exit for complete spans. Keep instrumented modules loaded until flush so their addresses can be resolved.

```sh
python3 tests/perf/function_trace/report.py /tmp/mainstream-spans.*.jsonl \
  --chrome /tmp/mainstream-timeline.json > /tmp/mainstream-hotspots.json
```

The JSON report ranks functions by cumulative self time, with call counts, cumulative inclusive time and maximum span duration. The timeline is Chrome Trace Event JSON, viewable in Perfetto or a compatible viewer. Function identity includes module and ELF offset, supporting ASLR and PIE; `addr2line` supplies C/C++ names and source locations. For moved binaries use repeated `--module-map /original/module=/saved/module` arguments. Preserve the exact build's binaries: a different binary can give incorrect names. Missing symbols remain visible as offsets. Capped traces are explicitly labelled incomplete; missing final summaries are rejected.

Durations use a monotonic wall clock. Inclusive time includes instrumented children; self time excludes them, including children hidden by the depth filter. Uninstrumented library work and blocking waits remain charged to the calling function. Nested spans overlap, as do concurrent threads: summing inclusive times does not give elapsed process time. Compiler inlining, optimization and instrumentation affect observed function boundaries. Nonlocal `longjmp` across instrumented frames is unsupported and can invalidate nesting. Reentrant hooks are ignored, including signal callbacks interrupting the recorder. These spans do not measure asynchronous GPU kernel duration and do not add device synchronization. Use GPU-specific profiling for exclusive GPU attribution.

Verification: `python3 tests/libs/trace/test_trace.py` builds and runs an instrumented nested/threaded fixture, checking disabled output, depths, self/inclusive timing, bounded retention and explicit drops. It also loads an instrumented object with `dlopen` into a host built without tracing, with and without the preload, and checks that a trace without spans is reported as incomplete. Every CMake build registers the same contract with CTest as `function_trace_contract`, whether or not the option is ON, so the default `ctest` run covers the recorder. Independent cross-family review is required before merge.
