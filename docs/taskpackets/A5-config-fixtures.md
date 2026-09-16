# Packet A5 — nvinfer Config-Fixture Corpus

**Model:** Kimi · **Wave:** 1 · **Blocked by:** A0 (repo+CI)

## Objective
Exhaustive compatibility test corpus for the nvinfer config grammar: every one of the 114 known keys, valid and invalid values, section structures, and round-trip cases.

## Inputs (read-only)
- `docs/research/contracts/nvinfer-config-keys.txt` (114 keys: INI + YAML parser union)
- Fork parsers: `src/gst-plugins/gst-nvinfer/gstnvinfer.cpp` (INI), `gstnvinfer_yaml_parser.cpp` (YAML) — read-only
- NVIDIA public docs for value ranges/defaults where parsers defer to them

## Ownership
- `tests/fixtures/nvinfer-config/**`, `tests/config_corpus/**` runner

## Method
1. For each key: minimal valid config, boundary values, invalid values (assert parse error), default-omitted case (assert documented default).
2. Cross-product spot checks: `[property]` + `[class-attrs-all]` + `[class-attrs-N]` combos; `process-mode` primary vs secondary variations; deprecated aliases (e.g., TAO-era `tlt-*` keys) → assert accepted-and-mapped or cleanly rejected, matching fork parser behavior.
3. Corpus runner executes the **fork's own parser code** compiled in the CPU container (no GPU): parse → dump normalized property struct → golden-compare.
4. Seed a fuzz corpus (invalid UTF-8, unterminated sections, duplicate keys, huge values) — crashes/hangs are failures.

## Verification gate (CI)
Corpus runs green against fork parser in the CPU container; every key from the list is covered (coverage report generated from the list mechanically).

## Done means
Any future parser regression (ours or upstream rebase) is caught by machine, and the YAML↔INI equivalence is continuously asserted.

## Forbidden
Modifying the parsers; inventing keys not in the list (unknown keys found in parsers → file issue, add to corpus with observed behavior documented).
