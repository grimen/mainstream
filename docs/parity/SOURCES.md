# Parity dump sources

**NVIDIA baseline:** DeepStream 9.1.0 (`v9.1.0`, published 2026-07-14)
**Dump fetched:** 2026-09-20T22:12:42Z
**Cache (not in git):** `~/.cache/mainstream/deepstream-docs/9.1/`
**Dump script:** `.grok/skills/deepstream-parity/scripts/dump-deepstream-docs.sh`
**Result:** 54 ok / 0 fail
**Update skill:** `/deepstream-parity` (`.grok/skills/deepstream-parity/SKILL.md`)

Do not commit the cache. Do not fetch EULA debs, NGC containers, or closed `.so` files.
`docs.nvidia.com` website terms are unverified (`docs/legal/COMPLIANCE-AUDIT.md` Q-L3); GitHub `NVIDIA/DeepStream` docs are CC-BY-4.0, source Apache-2.0.

When NVIDIA ships a new version, dump a **new** cache directory (`~/.cache/mainstream/deepstream-docs/<ver>/`). Do not overwrite 9.1.

## NVIDIA public docs (this dump)

| Kind | HTTP | Bytes | URL | Cache path |
|---|---:|---:|---|---|
| nvidia-text | 200 | 48047 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Overview.html | `nvidia-text/DS_Overview.html` |
| nvidia-text | 200 | 62537 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Release_notes.html | `nvidia-text/DS_Release_notes.html` |
| nvidia-text | 200 | 90521 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_Intro.html | `nvidia-text/DS_plugin_Intro.html` |
| nvidia-text | 200 | 44703 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_metadata.html | `nvidia-text/DS_plugin_metadata.html` |
| nvidia-text | 200 | 63083 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_C_Sample_Apps.html | `nvidia-text/DS_C_Sample_Apps.html` |
| nvidia-text | 200 | 61151 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Python_Sample_Apps.html | `nvidia-text/DS_Python_Sample_Apps.html` |
| nvidia-text | 200 | 137562 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_ref_app_deepstream.html | `nvidia-text/DS_ref_app_deepstream.html` |
| nvidia-text | 200 | 111653 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_RestServer.html | `nvidia-text/DS_RestServer.html` |
| nvidia-text | 200 | 62815 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_IoT.html | `nvidia-text/DS_IoT.html` |
| nvidia-text | 200 | 66267 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_docker_containers.html | `nvidia-text/DS_docker_containers.html` |
| nvidia-text | 200 | 55611 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Monorepo_FAQ.html | `nvidia-text/DS_Monorepo_FAQ.html` |
| nvidia-text | 200 | 115973 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdspreprocess.html | `nvidia-text/DS_plugin_gst-nvdspreprocess.html` |
| nvidia-text | 200 | 91121 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvinfer.html | `nvidia-text/DS_plugin_gst-nvinfer.html` |
| nvidia-text | 200 | 170577 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvinferserver.html | `nvidia-text/DS_plugin_gst-nvinferserver.html` |
| nvidia-text | 200 | 394482 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvtracker.html | `nvidia-text/DS_plugin_gst-nvtracker.html` |
| nvidia-text | 200 | 50785 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvstreammux.html | `nvidia-text/DS_plugin_gst-nvstreammux.html` |
| nvidia-text | 200 | 96484 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvstreammux2.html | `nvidia-text/DS_plugin_gst-nvstreammux2.html` |
| nvidia-text | 200 | 70039 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvstreamdemux.html | `nvidia-text/DS_plugin_gst-nvstreamdemux.html` |
| nvidia-text | 200 | 40854 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvmultistreamtiler.html | `nvidia-text/DS_plugin_gst-nvmultistreamtiler.html` |
| nvidia-text | 200 | 41638 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsosd.html | `nvidia-text/DS_plugin_gst-nvdsosd.html` |
| nvidia-text | 200 | 70477 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsmetautils.html | `nvidia-text/DS_plugin_gst-nvdsmetautils.html` |
| nvidia-text | 200 | 42499 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsmetamux.html | `nvidia-text/DS_plugin_gst-nvdsmetamux.html` |
| nvidia-text | 200 | 45504 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsvideotemplate.html | `nvidia-text/DS_plugin_gst-nvdsvideotemplate.html` |
| nvidia-text | 200 | 41932 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvvideoconvert.html | `nvidia-text/DS_plugin_gst-nvvideoconvert.html` |
| nvidia-text | 200 | 75989 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdewarper.html | `nvidia-text/DS_plugin_gst-nvdewarper.html` |
| nvidia-text | 200 | 41608 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvof.html | `nvidia-text/DS_plugin_gst-nvof.html` |
| nvidia-text | 200 | 36799 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvofvisual.html | `nvidia-text/DS_plugin_gst-nvofvisual.html` |
| nvidia-text | 200 | 37867 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvsegvisual.html | `nvidia-text/DS_plugin_gst-nvsegvisual.html` |
| nvidia-text | 200 | 59341 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvvideo4linux2.html | `nvidia-text/DS_plugin_gst-nvvideo4linux2.html` |
| nvidia-text | 200 | 39350 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvjpegdec.html | `nvidia-text/DS_plugin_gst-nvjpegdec.html` |
| nvidia-text | 200 | 36910 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvimagedec.html | `nvidia-text/DS_plugin_gst-nvimagedec.html` |
| nvidia-text | 200 | 37612 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvjpegenc.html | `nvidia-text/DS_plugin_gst-nvjpegenc.html` |
| nvidia-text | 200 | 36349 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvimageenc.html | `nvidia-text/DS_plugin_gst-nvimageenc.html` |
| nvidia-text | 200 | 52011 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvmsgconv.html | `nvidia-text/DS_plugin_gst-nvmsgconv.html` |
| nvidia-text | 200 | 179844 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvmsgbroker.html | `nvidia-text/DS_plugin_gst-nvmsgbroker.html` |
| nvidia-text | 200 | 59772 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsanalytics.html | `nvidia-text/DS_plugin_gst-nvdsanalytics.html` |
| nvidia-text | 200 | 72983 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsdynamicsrcbin.html | `nvidia-text/DS_plugin_gst-nvdsdynamicsrcbin.html` |
| nvidia-text | 200 | 66964 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsudpsrc.html | `nvidia-text/DS_plugin_gst-nvdsudpsrc.html` |
| nvidia-text | 200 | 85830 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsudpsink.html | `nvidia-text/DS_plugin_gst-nvdsudpsink.html` |
| nvidia-text | 200 | 51506 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdspostprocess.html | `nvidia-text/DS_plugin_gst-nvdspostprocess.html` |
| nvidia-text | 200 | 57962 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvds3dfilter.html | `nvidia-text/DS_plugin_gst-nvds3dfilter.html` |
| nvidia-text | 200 | 43326 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvds3dbridge.html | `nvidia-text/DS_plugin_gst-nvds3dbridge.html` |
| nvidia-text | 200 | 43683 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvds3dmixer.html | `nvidia-text/DS_plugin_gst-nvds3dmixer.html` |
| nvidia-text | 200 | 52187 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsucx.html | `nvidia-text/DS_plugin_gst-nvdsucx.html` |
| nvidia-text | 200 | 123326 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsxfer.html | `nvidia-text/DS_plugin_gst-nvdsxfer.html` |
| nvidia-text | 200 | 40899 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvvideotestsrc.html | `nvidia-text/DS_plugin_gst-nvvideotestsrc.html` |
| nvidia-text | 200 | 64580 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvmultiurisrcbin.html | `nvidia-text/DS_plugin_gst-nvmultiurisrcbin.html` |
| nvidia-text | 200 | 52579 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvreplay.html | `nvidia-text/DS_plugin_gst-nvreplay.html` |
| nvidia-text | 200 | 43942 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvurisrcbin.html | `nvidia-text/DS_plugin_gst-nvurisrcbin.html` |
| nvidia-text | 200 | 44466 | https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvunixfd.html | `nvidia-text/DS_plugin_gst-nvunixfd.html` |
| nvidia-api | 200 | 19972 | https://docs.nvidia.com/metropolis/deepstream/dev-guide/sdk-api/modules.html | `nvidia-api/modules.html` |
| github | 200 | 5333 | https://github.com/NVIDIA/DeepStream/blob/v9.1.0/src/gst-plugins/README.md | `github/gst-plugins-README.md` |
| github | 200 | 407 | https://api.github.com/repos/NVIDIA/DeepStream/contents/src/gst-plugins?ref=v9.1.0 | `github/gst-plugins-dirs.txt` |
| github | 200 | 38466 | https://api.github.com/repos/NVIDIA/DeepStream/releases/tags/v9.1.0 | `github/release.json` |

## Repo contracts (already in git — not copied into the cache)

| Path | Role |
|---|---|
| `docs/SPEC.md` | Architecture, v1 compatibility surface, DS 9.1 baseline |
| `docs/STATUS.md` | A8 one-pager (pointer only; scores live here in PARITY.md) |
| `docs/audit/BOUNDARY.md` | GREEN / YELLOW / RED / OUT map |
| `docs/audit/CLOSED-SET.md` | EULA-closed libs (listed, never dumped as binaries) |
| `docs/research/ELEMENTS.md` | 27 fork-registered elements |
| `docs/research/contracts/PORTING-MATRIX.md` | NvBufSurface / NvBufSurfTransform function rows |
| `docs/research/contracts/MUX-CONTRACT.md` | mux properties + config keys |
| `docs/research/contracts/nvinfer-config-keys.txt` | nvinfer INI/YAML keys |
| `docs/research/contracts/nvv4l2-properties.md` | decoder/encoder property table |
| `docs/research/contracts/META-MODEL.md` | metadata semantics |
| `src/libs/` on `integration/v0.1` | what actually exists |
| GitHub issues labeled `packet` | holes (#154–#158 and parked #7/#9/#33/#55) |
| https://github.com/NVIDIA-AI-IOT/deepstream_libraries | DS 9.1 Python CV meta-repo (samples + wheel pin); licenses are the three modules |
| https://github.com/CVCUDA/CV-CUDA | CV-CUDA Apache-2.0 |
| https://github.com/NVIDIA/nvImageCodec | nvImageCodec Apache-2.0 (`LICENSE.txt`) |
| https://pypi.org/project/PyNvVideoCodec/ | PyNvVideoCodec MIT wrapper; Video Codec SDK underneath |

## Not dumped (by policy)

- `deepstream-binaries-*.deb` / full SDK debs (EULA)
- NGC containers
- closed `.so` contents
- `docs.nvidia.com` JS/CSS/image trees
