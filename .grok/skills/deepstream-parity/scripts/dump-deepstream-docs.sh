#!/usr/bin/env bash
# Fetch NVIDIA DeepStream public docs + GitHub plugin READMEs into a local cache.
# Does not fetch EULA debs, NGC containers, or closed .so files.
# Does not write into the git tree.
set -euo pipefail

VERSION="${VERSION:-9.1}"
CACHE_ROOT="${CACHE_ROOT:-${HOME}/.cache/mainstream/deepstream-docs}"
OUT="${CACHE_ROOT}/${VERSION}"
TAG="${TAG:-v${VERSION}.0}"
TEXT_BASE="https://docs.nvidia.com/metropolis/deepstream/${VERSION}/text"
API_MODULES="https://docs.nvidia.com/metropolis/deepstream/dev-guide/sdk-api/modules.html"
GH_REPO="NVIDIA/DeepStream"
UA="mainstream-parity-dump/1.0"

usage() {
  cat <<EOF
Usage: $(basename "$0") [--version 9.1] [--tag v9.1.0] [--out DIR]
Env: VERSION, TAG, CACHE_ROOT
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version) VERSION="$2"; OUT="${CACHE_ROOT}/${VERSION}"; shift 2 ;;
    --tag) TAG="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown arg: $1" >&2; usage; exit 2 ;;
  esac
done

mkdir -p "${OUT}/nvidia-text" "${OUT}/nvidia-api" "${OUT}/github" "${OUT}/repo-index"
STAMP="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
MANIFEST="${OUT}/MANIFEST.tsv"
printf 'fetched_at\thttp\tbytes\turl\tpath\n' > "${MANIFEST}"

fetch() {
  local url="$1"
  local dest="$2"
  mkdir -p "$(dirname "$dest")"
  local code
  code="$(curl -sS -L --fail-with-body \
    --retry 2 --retry-delay 1 --max-time 45 \
    -A "$UA" \
    -o "$dest" -w '%{http_code}' \
    "$url" || true)"
  local bytes=0
  if [[ -f "$dest" ]]; then
    bytes="$(wc -c < "$dest" | tr -d ' ')"
  fi
  printf '%s\t%s\t%s\t%s\t%s\n' "$STAMP" "$code" "$bytes" "$url" "$dest" >> "$MANIFEST"
  if [[ "$code" != "200" ]]; then
    echo "WARN $code $url" >&2
    return 1
  fi
  return 0
}

PAGES=(
  DS_Overview.html
  DS_Release_notes.html
  DS_plugin_Intro.html
  DS_plugin_metadata.html
  DS_C_Sample_Apps.html
  DS_Python_Sample_Apps.html
  DS_ref_app_deepstream.html
  DS_RestServer.html
  DS_IoT.html
  DS_docker_containers.html
  DS_Monorepo_FAQ.html
  DS_plugin_gst-nvdspreprocess.html
  DS_plugin_gst-nvinfer.html
  DS_plugin_gst-nvinferserver.html
  DS_plugin_gst-nvtracker.html
  DS_plugin_gst-nvstreammux.html
  DS_plugin_gst-nvstreammux2.html
  DS_plugin_gst-nvstreamdemux.html
  DS_plugin_gst-nvmultistreamtiler.html
  DS_plugin_gst-nvdsosd.html
  DS_plugin_gst-nvdsmetautils.html
  DS_plugin_gst-nvdsmetamux.html
  DS_plugin_gst-nvdsvideotemplate.html
  DS_plugin_gst-nvvideoconvert.html
  DS_plugin_gst-nvdewarper.html
  DS_plugin_gst-nvof.html
  DS_plugin_gst-nvofvisual.html
  DS_plugin_gst-nvsegvisual.html
  DS_plugin_gst-nvvideo4linux2.html
  DS_plugin_gst-nvjpegdec.html
  DS_plugin_gst-nvimagedec.html
  DS_plugin_gst-nvjpegenc.html
  DS_plugin_gst-nvimageenc.html
  DS_plugin_gst-nvmsgconv.html
  DS_plugin_gst-nvmsgbroker.html
  DS_plugin_gst-nvdsanalytics.html
  DS_plugin_gst-nvdsdynamicsrcbin.html
  DS_plugin_gst-nvdsudpsrc.html
  DS_plugin_gst-nvdsudpsink.html
  DS_plugin_gst-nvdspostprocess.html
  DS_plugin_gst-nvds3dfilter.html
  DS_plugin_gst-nvds3dbridge.html
  DS_plugin_gst-nvds3dmixer.html
  DS_plugin_gst-nvdsucx.html
  DS_plugin_gst-nvdsxfer.html
  DS_plugin_gst-nvvideotestsrc.html
  DS_plugin_gst-nvmultiurisrcbin.html
  DS_plugin_gst-nvreplay.html
  DS_plugin_gst-nvurisrcbin.html
  DS_plugin_gst-nvunixfd.html
)

ok=0
fail=0
for page in "${PAGES[@]}"; do
  if fetch "${TEXT_BASE}/${page}" "${OUT}/nvidia-text/${page}"; then
    ok=$((ok + 1))
  else
    fail=$((fail + 1))
  fi
done

if fetch "$API_MODULES" "${OUT}/nvidia-api/modules.html"; then
  ok=$((ok + 1))
else
  fail=$((fail + 1))
fi

if command -v gh >/dev/null 2>&1; then
  if gh api "repos/${GH_REPO}/contents/src/gst-plugins/README.md?ref=${TAG}" \
      --jq '.content' 2>/dev/null | base64 -d > "${OUT}/github/gst-plugins-README.md" 2>/dev/null; then
    bytes="$(wc -c < "${OUT}/github/gst-plugins-README.md" | tr -d ' ')"
    printf '%s\t%s\t%s\t%s\t%s\n' "$STAMP" "200" "$bytes" \
      "https://github.com/${GH_REPO}/blob/${TAG}/src/gst-plugins/README.md" \
      "${OUT}/github/gst-plugins-README.md" >> "$MANIFEST"
    ok=$((ok + 1))
  else
    echo "WARN github gst-plugins README" >&2
    fail=$((fail + 1))
  fi
  if gh api "repos/${GH_REPO}/contents/src/gst-plugins?ref=${TAG}" \
      --jq '.[].name' > "${OUT}/github/gst-plugins-dirs.txt" 2>/dev/null; then
    bytes="$(wc -c < "${OUT}/github/gst-plugins-dirs.txt" | tr -d ' ')"
    printf '%s\t%s\t%s\t%s\t%s\n' "$STAMP" "200" "$bytes" \
      "https://api.github.com/repos/${GH_REPO}/contents/src/gst-plugins?ref=${TAG}" \
      "${OUT}/github/gst-plugins-dirs.txt" >> "$MANIFEST"
    ok=$((ok + 1))
  else
    fail=$((fail + 1))
  fi
  if gh api "repos/${GH_REPO}/releases/tags/${TAG}" > "${OUT}/github/release.json" 2>/dev/null; then
    bytes="$(wc -c < "${OUT}/github/release.json" | tr -d ' ')"
    printf '%s\t%s\t%s\t%s\t%s\n' "$STAMP" "200" "$bytes" \
      "https://api.github.com/repos/${GH_REPO}/releases/tags/${TAG}" \
      "${OUT}/github/release.json" >> "$MANIFEST"
    ok=$((ok + 1))
  else
    fail=$((fail + 1))
  fi
else
  echo "WARN gh not found; skipping GitHub dump" >&2
fi

cat > "${OUT}/META.txt" <<EOF
nvidia_version=${VERSION}
git_tag=${TAG}
fetched_at=${STAMP}
cache=${OUT}
ok=${ok}
fail=${fail}
never=EULA debs, NGC containers, closed .so, docs.nvidia.com JS/CSS trees
EOF

echo "dump complete: ok=${ok} fail=${fail} cache=${OUT}"
echo "manifest=${MANIFEST}"
exit 0
