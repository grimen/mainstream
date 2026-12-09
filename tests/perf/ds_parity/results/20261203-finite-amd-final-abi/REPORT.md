# Final-runtime finite stage conservation

All five AMD finite graphs pass independent raw/configuration/model/caps/clock audit through EOS. Each source contributes exactly 62 frames, and source, decoder, converter, mux, infer and sink totals reconcile independently. These are finite correctness observations, not throughput or latency results.

| Cell | Frames at every stage | Successful primary provider calls | Expected calls from observed batches |
|---|---:|---:|---:|
| n1_b1_tracker0 | 62 | 62 | 62 |
| n4_b4_tracker0 | 248 | 63 | 63 |
| n8_b8_tracker0 | 496 | 65 | 65 |
| n4_b4_tracker1 | 248 | 63 | 63 |
| n16_b16_tracker0 | 992 | 257 | 257 |

Provider calls are derived per nonempty observed batch and actual inference capacity, including partial batches; taking a single ceiling of aggregate frames would miss these boundaries. N16 retains capacity-four chunks. Every source progresses and reaches EOS without dropped or duplicated stage frames. Borrowed metadata is observed without changing references.

The five NVIDIA finite reference cases also pass the same frame-conservation checks, including all 992 N16 frames. NVIDIA private provider calls remain unmeasured; AMD call counts are not attributed to NVIDIA. Raw per-source totals, batch-size histograms, negotiated caps/memory features and exact identities are retained in [AUDIT.json](AUDIT.json) and the lossless archive. Every archive member is decompressed and rechecked for original digest/size.
