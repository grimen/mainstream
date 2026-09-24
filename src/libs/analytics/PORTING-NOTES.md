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
  divides by zero). `[roi-filtering-stream-N]` / `[overcrowding-stream-N]` are
  not parsed yet (#351). `osd-mode`, `display-font-size` and `display-obj-cnt`
  are accepted and ignored because no display meta is produced yet.
- `nvds_analytics_meta_fill.{h,cpp}`: `NvDsAnalyticCtx` results into the
  public `NvDsAnalyticsObjInfo` / `NvDsAnalyticsFrameMeta`, filled the way the
  DS element fills them. Every enabled line appears in `objLCCurrCnt` /
  `objLCCumCnt`, with 0 until it is crossed.

The gst element (`src/libs/gstelements/analytics`) takes `config-file`,
keeps one ctx per `pad_index` and attaches the user meta.
