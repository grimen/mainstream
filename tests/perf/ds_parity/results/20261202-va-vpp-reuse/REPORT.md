# RX 7900 XT VA processing-state reuse, 2026-12-02

Single-source H.264 1080p decode → VA-to-NVMM conversion → fakesink. Three runs per revision, each with thirty measured seconds after ten discarded seconds. The graph, stage tool binary/source, clip, compiler settings, and all other plugin hashes match. This is a stage diagnostic, separate from sustained pipeline acceptance.

| Revision | Median buffers/s | Run range |
|---|---:|---:|
| Before `33b6a8a2` | 235.639 | 229.936–238.062 |
| After `0a1f5afc` | 1155.693 | 1149.266–1157.398 |

Median stage speedup: **4.905×**. Every stable interval progresses. The faster graph completes three file-loop seeks per run.

The retained VA config/context/parameter buffer passes native lifecycle tests, changing-frame pixel checks, display/geometry transitions, injected failure/retry, uncached operation, and teardown checks. The application builds and the link-boundary guard is clean. Pipeline regression, sustained resource, metadata, matched-load latency, and parity gates remain separate.

Values are generated from `comparison.json`. Raw commands, logs, manifests, compiler settings, source hashes, and plugin/tool/clip digests are retained in `raw-evidence.tar.gz`; binaries are excluded. This short comparison does not provide a GPU-clock-pinned formal acceptance series.
