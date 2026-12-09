# Custom tile fixture and evidence contract

`manifest.json` fixes three solid RGB inputs, seed 461, media geometry, the
unchanged sample hashes, and the encoding provenance that a hardware run must
record. `generate_sources.py` emits twelve identical P6 frames per source and
checks their recorded hashes. `layout-model.json` is an independent oracle captured before runtime
output is inspected. Its four interior probes are far from tile and codec
boundaries, with a per-channel tolerance of 24.

The unchanged sample's rectangles cover all 1280x720 output pixels for every
source count. `background-blocker.json` records the source hash, public argument
surface, and coverage proof. `background_contract.py` checks that evidence and
computes that the three-source model has zero uncovered pixels. The hardware
verifier therefore fails closed: full packet acceptance is blocked until an
owner exposes a public unchanged-app configuration with a real canvas gap or
revises the background requirement. This draft does not claim background or
full hardware acceptance.

The CPU suite compiles and links the upstream source unchanged, checks its
source-level property/layout contract, accepts a deterministic custom-layout
frame, and proves a default 1x3 grid is rejected. It does not execute the sample
or load any GPU, VA, HIP, MIGraphX, CUDA-shim runtime, or DMABUF path.

Real acceptance is deliberately separate. An authorized hardware lane must
produce a decoded P6 frame and JSON evidence containing EOS, exact command,
device and plugin identity, negotiated caps/memory type, media hashes, and the
recorded manifest/model hashes. Run `acceptance.py` with
`CUSTOM_TILE_ENABLE_HARDWARE=1`, `--evidence`, and `--frame`; missing or synthetic
evidence fails closed.
