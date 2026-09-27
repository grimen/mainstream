# nvds_analytics port

Copied from Apache-2.0 `src/utils/nvds_analytics/{nvds_analytics.cpp,h}`.
CPU-only geometry on object boxes (no CUDA/HIP).

Additions (mainstream, #352):

- `nvds_analytics_config.{h,cpp}`: GKeyFile parser for `[property]`,
  `[line-crossing-stream-N]` and `[direction-detection-stream-N]`. Key names
  and defaults are the ones in the Apache `nvdsanalytics_property_parser.cpp`:
  group `enable` defaults to 0, LC `mode` to loose, DIR `mode` to balanced,
  `extended` to 1, and a repeated label replaces the earlier one.
  Differences from that parser: a wrong number of values and
  `config-width/height <= 0` are errors (upstream reads past a short list or
  divides by zero).

Additions (mainstream, #351):

- `[roi-filtering-stream-N]` and `[overcrowding-stream-N]` now parse named
  polygons, enable/class filters, inverse ROI, and the OC object/time thresholds.
  Multiple named polygons in one group are retained. Invalid polygons (fewer
  than three points, odd coordinates, or negative coordinates) fail parsing.
- The existing CPU `NvDsAnalyticCtx` consumes these stream settings and fills
  ROI counts and overcrowding status; the shipped sample config is exercised
  by the parser and runtime contract test. The upstream CPU analytics core
  leaves `time-threshold` as a FIXME. The additive `NvDsOvercrowdingGate`
  keeps a per-stream, per-area continuous interval at or above the object
  threshold and delays the frame event until the configured time has elapsed.
  The element applies it before filling frame metadata and display labels.
- `nvds_analytics_meta_fill.{h,cpp}`: `NvDsAnalyticCtx` results into the
  public `NvDsAnalyticsObjInfo` / `NvDsAnalyticsFrameMeta`, filled the way the
  DS element fills them. Every enabled line appears in `objLCCurrCnt` /
  `objLCCumCnt`, with 0 until it is crossed.

Additions (mainstream, #317):

- `[property] osd-mode` (0..2, default 2; anything else is an error),
  `display-font-size` (default 12, 0 keeps 12, negative is an error) and
  `display-obj-cnt` (default off) are parsed into `NvDsAnalyticsConfig`.
- `nvds_analytics_fill_frame_osd()` builds the frame display items the DS
  element adds: the "Count for ClassId<N>=<M> ..." label (display-obj-cnt,
  any osd-mode), and for osd-mode 1/2 a label plus closed polygon per enabled
  ROI (yellow) / overcrowding ROI (orange), a label plus arrow per direction
  (red), a label plus direction arrow plus line per line crossing (green).
  osd-mode 2 puts the counts into the labels (`RF=3`,
  `OC OverCrowding=True, Count=5`, `Exit=7`). Labels use display-font-size,
  Serif, black background; lines are 2 px. The element copies the items into
  as many `NvDsDisplayMeta` as needed (16 labels / 16 lines each).
- `nvds_analytics_fill_obj_osd()`: osd-mode 2 object text, as DS
  `attach_metadata_object`: the status is appended to an existing label or
  becomes the label 10 px above the box, and ROI / LC hits invert the box
  border color. Differences: offsets and arrow-head points that would be
  negative are clamped to 0 (DS wraps them in the unsigned OSD fields), and
  labels are not cut at MAX_LABEL_SIZE.

The gst element (`src/libs/gstelements/analytics`) takes `config-file`,
keeps one ctx per `pad_index` and attaches the user meta.
