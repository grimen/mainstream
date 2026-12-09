# Graph capture startup and recovery follow-up

Real YOLO11n B8 pipeline retries at `122156ad` and `acfc8422` failed while HIP capture invalidated concurrent frontend synchronization. Stream replacement fixed provider recovery but did not repair a frontend call that HIP had already rejected. Both failed series and regression logs are retained.

At `6b83637a`, capture requires an explicit quiescent startup scope and seals before streaming. Program-owned device input staging preserves captured addresses across partial batches and changing caller pointers. The private preparation API prevents capture during dynamic reload. Frozen headers and exported ABI remain unchanged.

The first corrected RX 7900 XT B8 pipeline observation completes with 717.000 aggregate FPS and 32 stable post-discard rows. All eight sources progress, teardown succeeds, and device counters report no host mux/inference input or VA host bridge. Each context captures once, executes two ordinary warm-ups, and reports 1,910 replays with zero fallbacks. This is a short diagnostic, not sustained acceptance or a matched-load p99 result.

Provider admission/staging/error gates pass 4/4 in 3.48 s. The startup integration initially failed nineteen assertions; graph-enabled nvinfer base/functional/scheduler/numerical-device gates pass 4/4 in 21.49 s, with actual replay observed. Default-mode provider/nvinfer checks pass 8/8 in 23.14 s. Tests preserve finite full outputs, changing inputs, B8 padding, independent contexts, failure sealing and ordinary dynamic preparation. The public-wrapper microbenchmark now seals capture after its ten warm-up calls; a CPU orchestration regression verifies the measured phase cannot capture.

`summary.json` binds the completed B8 observation to source/app/plugin/build/model/cache/harness digests. Its raw log hash was verified before archiving. The archive retains failed pipeline history, corrected B8 raw files/configs/resources/telemetry, driver sources, and red/green native logs. Models, compiled programs and binaries are excluded. Remaining pipeline cells, updated provider measurements, metadata/looping/resources and matched-load p99 remain open.
