# Goldens Normalization Field Table (A6 integrity boundary, made exact)

**Schema source:** `includes/nvdsmeta_schema.h` (open, frozen). Verified fields present: `version, placeId, sensorId, frameId, timestampNs, objectId, objType, category(vehicles/persons ext), confidence, bbox, region, eventType, signature` (+ vehicle/person extension objects ×8 occurrences).

## Per-field rules (msgconv minimal payload, strict mode)

| Field | Rule |
|---|---|
| `version` | exact |
| `placeId` / `sensorId` / `frameId` | exact |
| `timestampNs` | **STRIP** (wallclock — nondeterministic across runs) |
| `ntpTimestamp` (when present) | exact; no approved STRIP rule |
| `objectId` | exact (deterministic pipelines; statistical mode: ID-stability metric instead) |
| `objType` / `category` (+ extension fields: vehicle type/make/color, person age/gender…) | exact |
| `confidence` | round to 1e-4 relative |
| `bbox[4]` (x,y,w,h) | round to 1e-4 relative (float paths); exact when integral upstream |
| `region`, `coordinates` | round 1e-4 |
| `eventType` (entry/exit/absent events) | exact, with event ordering asserted |
| `objectCount` aggregates | exact |
| `signature` | STRIP (HMAC of stripped+rounded content — recompute both sides if cryptographic parity is ever tested; not v1) |

**Rules of the rules (A6 packet enforcement):**
1. Only fields in this table may be normalized; anything else = diff noise = real regression.
2. Adding a STRIP/round rule requires A8 sign-off + ledger entry (spec TEST-ABI §5 integrity).
3. Tracker-enabled pipelines run statistical mode: per-frame-count, ID-transition-matrix similarity ≥ threshold (defined in A6 config; threshold itself versioned with the corpus).
