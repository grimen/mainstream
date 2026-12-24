#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Source of truth for cpu-ci and local host packages (no ROCm / no NVIDIA).
# cpu-ci.yml must call this script — do not duplicate the package list there.
#
# Usage:
#   sudo sh scripts/install-cpu-deps.sh       # install and verify (apt or pacman)
#   scripts/install-cpu-deps.sh --print       # print packages for this distro
#   scripts/install-cpu-deps.sh --check       # fail if build/runtime pieces missing
#   nix develop --command sh scripts/install-cpu-deps.sh  # verify without sudo
#
# Why these packages exist (edit here when a packet needs a new host dep):
#   cmake ninja pkg-config python3 binutils
#       configure, .pc files, pyds tests, linker-oracle (nm)
#   python3-numpy / python-numpy
#   python3-yaml / python-yaml          — Python test harnesses read YAML configs
#       pyds suite, probe hooks, and the SONYC audio frontend
#   ruff
#       required Python formatter and linter for tools/lint.sh
#   just
#       task runner for `just test` and the other Justfile recipes; from the
#       distro (Ubuntu 24.04 universe, Arch extra), else the official
#       just.systems installer into /usr/local/bin
#   gcc/g++ / build-essential / base-devel
#       Tier-1 C/C++ libs
#   glib2 + GStreamer -dev
#       every gst element
#   gstreamer plugins-base/good/bad/ugly + tools
#       filesrc, videotestsrc, h264parse (gst-plugins-bad),
#       x264enc (gst-plugins-ugly) for a real Annex-B clip,
#       mp4mux and matroskamux (gst-plugins-good) for sample fixtures,
#       gst-launch-1.0
#   gst-libav / gstreamer1.0-libav
#       avdec_h264 software decode and avenc_mpeg4 for app MP4 sink tests
#   ffmpeg
#       ffprobe, which several app and binding tests run on their media
#   yaml-cpp
#       NvDsYamlParser (yml-parser packet)
#   python3-setuptools / python-setuptools
#       mainstream CLI wheel builds
#   libssl-dev / openssl
#       nvds_otel HTTPS support
#   libjpeg-turbo
#       nvimgcodec JPEG options and clean-room nvds_obj_encode JPEG fallback
#   libtiff
#       nvimgcodec TIFF round-trip and multipage fixtures
#   librdkafka / hiredis
#       nvmsgbroker Kafka + Redis protocol adapters
#
# Not installed by this script (optional, large / hardware-specific):
#   ROCm HIP MIGraphX libva mesa-VCN  — AMD GPU path; install from distro/ROCm
#   onnxruntime (MIGraphX EP)         — ORT fallback; not required for cpu-ci
set -eu

usage() {
    [ "$#" -eq 0 ] || echo "unknown argument: $1" >&2
    echo "usage: $0 [--print|--check|--help]" >&2
    exit 2
}

MODE=install
case "${1:-}" in
    "") ;;
    --print) MODE=print ;;
    --check) MODE=check ;;
    -h | --help)
        sed -n '2,32p' "$0"
        exit 0
        ;;
    *) usage "$1" ;;
esac

id=unknown
id_like=
if [ -f /etc/os-release ]; then
    # shellcheck disable=SC1091
    . /etc/os-release
    id=$ID
    id_like=${ID_LIKE:-}
fi

# Debian/Ubuntu names (cpu-ci container: ubuntu:24.04)
DEB_PKGS="
build-essential
cmake
ninja-build
pkg-config
libglib2.0-dev
libgstreamer1.0-dev
libgstreamer-plugins-base1.0-dev
gstreamer1.0-plugins-base
gstreamer1.0-plugins-good
gstreamer1.0-plugins-bad
gstreamer1.0-plugins-ugly
gstreamer1.0-libav
ffmpeg
gstreamer1.0-tools
gir1.2-gst-rtsp-server-1.0
libyaml-cpp-dev
libgstrtspserver-1.0-dev
libjson-glib-dev
libjpeg-dev
libturbojpeg0-dev
libtiff-dev
libssl-dev
librdkafka-dev
libhiredis-dev
libssl-dev
libpcre2-dev
libunwind-dev
libdw-dev
libmount-dev
liborc-0.4-dev
python3
python3-pip
python3-gi
python3-numpy
python3-yaml
python3-setuptools
binutils
"

# Arch / Omarchy names
ARCH_PKGS="
base-devel
cmake
ninja
pkgconf
glib2
gstreamer
gst-plugins-base
gst-plugins-good
gst-plugins-bad
gst-plugins-ugly
gst-libav
gst-rtsp-server
ffmpeg
yaml-cpp
libjpeg-turbo
libtiff
librdkafka
hiredis
openssl
pcre2
libunwind
elfutils
util-linux
orc
python
python-gobject
python-numpy
python-yaml
python-setuptools
ruff
just
binutils
"

pkgs_for_distro() {
    case "$id" in
        ubuntu | debian | linuxmint | pop) echo "$DEB_PKGS"; return ;;
        arch | manjaro | endeavouros | omarchy) echo "$ARCH_PKGS"; return ;;
    esac
    case " $id_like " in
        *" debian "* | *" ubuntu "*) echo "$DEB_PKGS"; return ;;
        *" arch "*) echo "$ARCH_PKGS"; return ;;
    esac
    echo "unsupported distro: $id (ID_LIKE=$id_like; expected debian/ubuntu or arch)" >&2
    exit 1
}

flatten() {
    echo "$1" | tr '\n' ' ' | sed 's/  */ /g; s/^ //; s/ $//'
}

need_cmd() {
    command -v "$1" >/dev/null 2>&1 || {
        echo "missing command: $1" >&2
        return 1
    }
}

do_print() {
    flatten "$(pkgs_for_distro)"
    echo
}

# just: Arch gets it from ARCH_PKGS. Debian-family releases without a `just`
# package (older than Ubuntu 24.04 / Debian 13) use the official installer.
install_just() {
    command -v just >/dev/null 2>&1 && return 0
    case " $id $id_like " in
        *" ubuntu "* | *" debian "*)
            apt_cmd="apt-get"
            [ "$(id -u)" -eq 0 ] || apt_cmd="sudo apt-get"
            if $apt_cmd install -y -qq just; then
                return 0
            fi
            ;;
    esac
    # Other distros: the pinned musl release, checked against its sha256.
    just_version=1.40.0
    case "$(uname -m)" in
        x86_64) just_arch=x86_64 just_sha=181b91d0ceebe8a57723fb648ed2ce1a44d849438ce2e658339df4f8db5f1263 ;;
        aarch64 | arm64) just_arch=aarch64 just_sha=d065d0df1a1f99529869fba8a5b3e0a25c1795b9007099b00dfabe29c7c1f7b6 ;;
        *)
            echo "install just from https://just.systems for $(uname -m)" >&2
            return 1
            ;;
    esac
    need_cmd curl || {
        echo "curl is required to install just on this distro" >&2
        return 1
    }
    sudo_cmd=
    [ "$(id -u)" -eq 0 ] || sudo_cmd=sudo
    tmp=$(mktemp -d)
    curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error \
        -o "$tmp/just.tar.gz" \
        "https://github.com/casey/just/releases/download/$just_version/just-$just_version-$just_arch-unknown-linux-musl.tar.gz"
    if ! echo "$just_sha  $tmp/just.tar.gz" | sha256sum -c - >/dev/null; then
        echo "just $just_version download does not match its pinned sha256" >&2
        rm -rf "$tmp"
        return 1
    fi
    tar -xzf "$tmp/just.tar.gz" -C "$tmp" just
    $sudo_cmd install -m 755 "$tmp/just" /usr/local/bin/just
    rm -rf "$tmp"
}

do_install() {
    if [ -n "${IN_NIX_SHELL:-}" ]; then
        echo "Nix dev shell active; verifying Nix-provided dependencies without system installation"
        return
    fi
    pkgs=$(flatten "$(pkgs_for_distro)")
    case "$id" in
        ubuntu | debian | linuxmint | pop)
            export DEBIAN_FRONTEND=noninteractive
            apt_cmd="apt-get"
            if [ "$(id -u)" -ne 0 ]; then
                apt_cmd="sudo apt-get"
            fi
            $apt_cmd update -qq
            # shellcheck disable=SC2086
            $apt_cmd install -y -qq $pkgs
            ;;
        arch | manjaro | endeavouros | omarchy)
            pac_cmd="pacman"
            if [ "$(id -u)" -ne 0 ]; then
                pac_cmd="sudo pacman"
            fi
            # shellcheck disable=SC2086
            $pac_cmd -S --needed --noconfirm $pkgs
            ;;
        *)
            # ID_LIKE-only distros (e.g. some debian derivatives)
            case " $id_like " in
                *" debian "* | *" ubuntu "*)
                    export DEBIAN_FRONTEND=noninteractive
                    apt_cmd="apt-get"
                    [ "$(id -u)" -eq 0 ] || apt_cmd="sudo apt-get"
                    $apt_cmd update -qq
                    # shellcheck disable=SC2086
                    $apt_cmd install -y -qq $pkgs
                    ;;
                *" arch "*)
                    pac_cmd="pacman"
                    [ "$(id -u)" -eq 0 ] || pac_cmd="sudo pacman"
                    # shellcheck disable=SC2086
                    $pac_cmd -S --needed --noconfirm $pkgs
                    ;;
            esac
            ;;
    esac
    install_just
    # Pin Ubuntu's Ruff to the CI and developer-shell version. Arch installs
    # its distro package above.
    case " $id $id_like " in
        *" ubuntu "* | *" debian "*)
            python3 -m pip install --break-system-packages --no-cache-dir 'ruff==0.16.7'
            ;;
    esac
}

do_check() {
    fail=0
    need_cmd cmake || fail=1
    need_cmd ninja || fail=1
    need_cmd pkg-config || fail=1
    need_cmd python3 || fail=1
    need_cmd ruff || fail=1
    command -v just >/dev/null 2>&1 || echo "note: just not found (optional; needed only for the Justfile recipes)" >&2
    need_cmd nm || fail=1
    need_cmd ffprobe || fail=1
    if ! pkg-config --exists gstreamer-1.0; then
        echo "missing pkg-config: gstreamer-1.0" >&2
        fail=1
    fi
    if ! pkg-config --exists glib-2.0; then
        echo "missing pkg-config: glib-2.0 (including sysprof-capture/pcre2 dependencies)" >&2
        fail=1
    fi
    if ! pkg-config --exists yaml-cpp; then
        echo "missing pkg-config: yaml-cpp" >&2
        fail=1
    fi
    if ! pkg-config --exists openssl; then
        echo "missing pkg-config: openssl (libssl-dev / openssl)" >&2
        fail=1
    fi
    if ! pkg-config --exists libturbojpeg; then
        echo "missing pkg-config: libturbojpeg (libturbojpeg0-dev / libjpeg-turbo)" >&2
        fail=1
    fi
    if ! pkg-config --exists libtiff-4; then
        echo "missing pkg-config: libtiff-4 (libtiff-dev / libtiff)" >&2
        fail=1
    fi
    if ! pkg-config --exists rdkafka; then
        echo "missing pkg-config: rdkafka (librdkafka-dev / librdkafka)" >&2
        fail=1
    fi
    if ! pkg-config --exists hiredis; then
        echo "missing pkg-config: hiredis" >&2
        fail=1
    fi
    if ! command -v gst-inspect-1.0 >/dev/null 2>&1; then
        echo "missing command: gst-inspect-1.0 (gstreamer1.0-tools / gstreamer)" >&2
        fail=1
    else
        if ! gst-inspect-1.0 h264parse >/dev/null 2>&1; then
            echo "missing GStreamer element: h264parse (gst-plugins-bad)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 x264enc >/dev/null 2>&1; then
            echo "missing GStreamer element: x264enc (gst-plugins-ugly)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 mp4mux >/dev/null 2>&1; then
            echo "missing GStreamer element: mp4mux (gst-plugins-good / gstreamer1.0-plugins-good)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 matroskamux >/dev/null 2>&1; then
            echo "missing GStreamer element: matroskamux (gst-plugins-good / gstreamer1.0-plugins-good)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 avdec_h264 >/dev/null 2>&1; then
            echo "missing GStreamer element: avdec_h264 (gst-libav / gstreamer1.0-libav)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 avenc_mpeg4 >/dev/null 2>&1; then
            echo "missing GStreamer element: avenc_mpeg4 (gst-libav / gstreamer1.0-libav)" >&2
            fail=1
        fi
        if ! gst-inspect-1.0 filesrc >/dev/null 2>&1; then
            echo "missing GStreamer element: filesrc" >&2
            fail=1
        fi
    fi
    if ! python3 -c 'import numpy' >/dev/null 2>&1; then
        echo "missing Python numpy (python3-numpy / python-numpy)" >&2
        fail=1
    fi
    if ! python3 -c 'import yaml' >/dev/null 2>&1; then
        echo "missing Python yaml (python3-yaml / python-yaml)" >&2
        fail=1
    fi
    if ! python3 -c 'import gi; gi.require_version("GstRtspServer", "1.0"); from gi.repository import GstRtspServer' >/dev/null 2>&1; then
        echo "missing Python GstRtspServer GI binding (python3-gi + gir1.2-gst-rtsp-server-1.0 / python-gobject + gst-rtsp-server)" >&2
        fail=1
    fi
    if [ "$fail" -ne 0 ]; then
        if [ -n "${IN_NIX_SHELL:-}" ]; then
            echo "Nix dev shell dependency check failed; review flake inputs and rerun nix develop" >&2
        else
            echo "install-cpu-deps --check failed. Install and verify with: sudo sh $0" >&2
        fi
        exit 1
    fi
    echo "install-cpu-deps --check: ok"
}

case "$MODE" in
    print) do_print ;;
    check) do_check ;;
    install) do_install; do_check ;;
esac
