# Native resource-observer compatibility

These are separate diagnostic runs on parser-scope runtime `e1dd2d56`, not
performance measurements or a bounded-memory acceptance result.

- The initial full observer failed with command-submission ENOMEM after opaque
  release callbacks could not resolve the originating locally loaded API. Its
  allocation/release counts are invalid. This instrumentation failure does not
  invalidate the separate uninstrumented pipeline matrix.
- After origin-aware release resolution, the second run stopped immediately on
  an unresolved locally bound `NvBufSurfaceDestroy`. Surface API copies inside
  plugins cannot safely be covered through interposition alone.
- The third run explicitly disables surface interposition
  (`MAINSTREAM_PERF_NO_SURFACE=1`). It completes a five-second measured window
  after five discarded seconds, with 15 resource snapshots and no overflow,
  untracked-release, binding or resolution errors. All observed HIP and VA groups
  balance at teardown: zero live objects and bytes. `surface_observation: false`
  leaves NvBufSurface counts unmeasured; zero counters are not measured zeros.

These historical observer builds did not separate inherited exec-helper output
paths or record snapshot PIDs. Their snapshots therefore do not establish
PID-audited resource coverage. The maintained observer now supports PID-scoped
files; final native profiles must use that mode and repeat compatibility checks.

The final heap retains about 362 MB of free arena capacity while only about
5.8 MB is in use, illustrating why RSS alone cannot identify a live allocation
leak. This short run does not establish a sustained memory bound. Final-runtime
compatibility, instrumented overhead and 300-second profiles remain separate.

`evidence.tar.zst` retains all three raw failures/results, exact observer sources
verified against recorded source hashes, and drivers. The first two runs did
not record driver digests; their saved drivers are supporting context, not a
retrospective provenance claim. The successful third run binds its driver hash.
Every archive member was decompressed and verified against `FILES.json`.
