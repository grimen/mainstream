# Native B16 public-provider capability and throughput

The separately linked B16 benchmark passes numerical equivalence, preflight, warm-up and all three 300-second measurements on final runtime `90810df3`. Complete transport and the maintained supplemental raw auditor pass. The source, model, provider library, build settings and controls match the accepted core runtime; the newer benchmark executable has its own explicit hashes.

All 11,289,600 output values from sixteen distinct samples match sixteen independent B1 references. Output shape is `[16,84,8400]`, with zero mismatches, non-finite values or observed absolute error under the predeclared absolute 0.02 plus relative 0.02 tolerance. Reference and B16 graph counters each show one capture, ordinary warm-up execution, replay and zero fallbacks. The B1 context is destroyed before creating B16. This demonstrates this frozen model/provider/device combination, not arbitrary-model support.

| Run | Measured seconds | Actual batch | Compiled batch | Useful FPS |
|---|---:|---:|---:|---:|
| run1 | 300.004469 | 16 | 16 | 1484.137890 |
| run2 | 300.004075 | 16 | 16 | 1490.699749 |
| run3 | 300.001231 | 16 | 16 | 1491.087217 |

The three-run median is **1490.70 FPS**, range 1484.14–1491.09. The independently audited NVIDIA B16 reference is 718.45 FPS, giving 2.075× under the declared protocols. This exceeds the numeric 0.8 threshold against the available reference. RX 7900 XT and RTX 4060 Laptop are different hardware classes; a formal same-class claim remains unmeasured. AMD graph replay and NVIDIA CUDA Graph disabled remain explicit, with FP16 compute and device input/output.

The historical four-cell core binary and manifest are unchanged: their N16 direct field remains unmeasured. This is a new supplemental same-shape B16 result, not a relabelled B4 engine or replacement core rate. Production N16 still uses documented capacity-four chunks; no runtime batching policy changes here.

The maintained auditor reopens numerical/timed logs, execution records, PID/clock samples and all declared hashes; checks shape, all-value comparison scope/tolerance, graph protocol, complete warm-up and three sustained windows; recomputes rates/medians; and binds source/library/model/build/control identity back to freshly audited core evidence. Its malformed/missing/changed/short/partial-batch tests are in the maintained 61-test harness suite.

The lossless archive retains all transported native observations, exact benchmark/admission package, controllers and maintained auditor/tests. Every member is decompressed and rechecked for original digest and byte count. Weights, engines, caches and executables are excluded; their identities remain recorded. [AUDIT.json](AUDIT.json) preserves the full proof, and [COMPARISON.json](COMPARISON.json) keeps the cross-class reference calculation separate from formal acceptance.
