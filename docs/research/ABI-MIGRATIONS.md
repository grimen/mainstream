# ABI migrations

## 2026-09-30 — `provider_migraphx`: compile target introspection (#625)

`provider_compile_target(void)` is an intentional additive C ABI export in the
frozen provider interface. It returns `"gpu"` or `"ref"` after a successful
MIGraphX compile, and an empty string before one. `nvinfer` uses it to record
the selected target. The symbol is now listed in `abi/provider_migraphx.sym`,
so the linker oracle checks that the export remains available.

Migration: existing callers need no change. Callers that use the new
introspection function should compile against the frozen `provider.h` and link
`provider_migraphx`; they should treat the returned string as borrowed data.
This golden update adds a symbol and does not change existing signatures or
struct layout.
