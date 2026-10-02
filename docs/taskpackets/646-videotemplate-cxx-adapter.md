# Packet #646 — open C++ video-template custom-library path

**Issue:** #646 · **Parent acceptance:** #456 · **Related runtime:** #358 (closed) · **Base:** `integration/v0.1`
**Status:** AMD gate passed on RX 7900 XT (two runs). `nvdsvideotemplate` loads an open `IDSCustomLibrary` when `ProcessBuffer` and `DestroyCustomAlgoCtx` are both absent, calls `CreateCustomAlgoCtx(GObject*)` with the element, and delivers `DSCustom_CreateParams` only through `SetInitParams`. The C callback ABI stays the path when both markers are exported. Explicit cross-load fails before the call. The #456 sample and yaml are unmodified; the gate bind-mounts the open library at the yaml's `libnvds_vpicanmatch.so` path and does not open that blob. #456 stays open.

## Boundary and ownership

The implementation owner is the `nvdsvideotemplate` CODEOWNER for `src/libs/gstelements/videotemplate/` and `tests/libs/gstelements/videotemplate/`; coordinate A0-owned build wiring separately. The open upstream C++ declarations in `src/gst-plugins/gst-nvdsvideotemplate/includes/nvdscustomlib_interface.hpp` and factory are read-only contract inputs. Do not change the #456 sample or its packet tree, `includes/`, seam headers, or inspect/link the VPI closed-set `libnvds_vpicanmatch.so`. #358 is historical context, not a reopened packet.

## Compatibility contract

Define and implement a portable path by which `nvdsvideotemplate` can load an **open** C++ `IDSCustomLibrary` implementation through its factory, call virtual `SetInitParams`, `SetProperty`, `HandleEvent`, `QueryProperties`, `GetCompatibleCaps`, and `ProcessBuffer`, and destroy it through its virtual destructor. The upstream factory passes a `GObject*` to its `CreateCustomAlgoCtx` symbol while its bundled sample declares a `DSCustom_CreateParams*` argument; resolve and document this open-source discrepancy with an explicit, tested constructor contract before implementing an adapter. Preserve buffer ownership, caps references, event forwarding, result-code mapping (`Ok`, `Drop`, `Async`, `Error`), and frame/display metadata. Document selection of this path versus the existing C callback ABI; never reinterpret one function signature as the other or guess based on symbol name alone. The adapter may translate open C++ types at the boundary, but must not require a change to the custom library or frozen headers.

Tested constructor contract: `CreateCustomAlgoCtx` is `IDSCustomLibrary *(*)(GObject *)` and is called with the element. `DSCustom_CreateParams` is passed only to `SetInitParams`. Selection does not look at the `CreateCustomAlgoCtx` name. Both `ProcessBuffer` and `DestroyCustomAlgoCtx` exported selects the existing C callback ABI; neither exported selects this C++ path; exactly one exported is an error and the factory symbol is not called. `customlib-abi` `auto|c|cxx` (property or config key) overrides that. `auto` is the default, so the unmodified can app keeps working. A C++ `QueryProperties` return is `g_free`'d. `BufferResult` is mapped explicitly onto the portable 0/1/2/3 codes.

## Verification gate, written before implementation

1. Build two small open test libraries independently of the adapter: one C++ `IDSCustomLibrary`, one existing C callback ABI. Test explicit ABI selection, creation arguments, method dispatch, caps ownership, event/metadata propagation, result codes, teardown, and repeated load/unload. Cross-loading through the wrong ABI must fail safely.
2. Add negative cases for missing/failed factory, null context, unsupported format, process error, async/drop semantics, and unload with in-flight buffers. Sanitizer or leak checks should cover ownership boundaries.
3. Run local build/CTest/linker and boundary checks with no VPI binary. On the AMD gate, #456 must run its clean-room open orientation library through the C++ path, produce per-input orientation display metadata, and reach EOS. Explicit AMD selection fails on missing runtime/prereqs; CPU-only evidence leaves final acceptance open.

Do not require GitHub Actions to ship the draft PR. GPU execution waits for the assigned hardware lane.

## Done

Both open ABI test libraries pass, the C++ path is documented and selected without signature confusion, and the relevant #456 AMD acceptance succeeds. The implementation PR uses `Closes #646` and `Refs #55`; keep #456 open until its full gate passes.
