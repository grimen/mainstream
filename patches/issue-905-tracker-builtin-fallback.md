# issue-905 — built-in tracker fallback

Owner: issue #905. Class B: upstream runtime source change.

Stock applications can hardcode `/opt/nvidia` tracker libraries. On hosts where
that library is unavailable, `src/libs/gstelements/nvtracker/gstnvtracker.cpp`
now selects Mainstream's built-in NvMOT implementation instead of silently
passing detections through without tracking IDs. The in-file notice records
this issue. The unit test requires a real tracking ID after a failed external
`dlopen`, and the stock analytics app uses those IDs for line crossing.
