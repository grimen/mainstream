#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Install the pinned `just` release, checked against its sha256. No sudo:
#   sh scripts/install-just.sh            # into ~/.local/bin
#   sh scripts/install-just.sh --to DIR   # anywhere else (install-cpu-deps.sh
#                                         # uses /usr/local/bin as root)
# Does nothing when `just` is already on PATH or in the target directory.
set -eu

version=1.40.0
to="$HOME/.local/bin"
case "${1:-}" in
    "") ;;
    --to)
        [ "$#" -eq 2 ] || { echo "usage: $0 [--to DIR]" >&2; exit 2; }
        to=$2
        ;;
    -h | --help)
        echo "usage: $0 [--to DIR]   install just $version (default DIR: ~/.local/bin)"
        exit 0
        ;;
    *) echo "usage: $0 [--to DIR]" >&2; exit 2 ;;
esac

if command -v just >/dev/null 2>&1; then
    echo "just already installed: $(command -v just)"
    exit 0
fi
if [ -x "$to/just" ]; then
    echo "just already installed: $to/just"
else
    case "$(uname -s)-$(uname -m)" in
        Linux-x86_64)
            arch=x86_64-unknown-linux-musl
            sha=181b91d0ceebe8a57723fb648ed2ce1a44d849438ce2e658339df4f8db5f1263
            ;;
        Linux-aarch64 | Linux-arm64)
            arch=aarch64-unknown-linux-musl
            sha=d065d0df1a1f99529869fba8a5b3e0a25c1795b9007099b00dfabe29c7c1f7b6
            ;;
        *)
            echo "no pinned just build for $(uname -s) $(uname -m); see https://just.systems" >&2
            exit 1
            ;;
    esac
    command -v curl >/dev/null 2>&1 || { echo "curl is required" >&2; exit 1; }
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error \
        -o "$tmp/just.tar.gz" \
        "https://github.com/casey/just/releases/download/$version/just-$version-$arch.tar.gz"
    if ! echo "$sha  $tmp/just.tar.gz" | sha256sum -c - >/dev/null 2>&1; then
        echo "just $version download does not match its pinned sha256" >&2
        exit 1
    fi
    tar -xzf "$tmp/just.tar.gz" -C "$tmp" just
    mkdir -p "$to"
    install -m 755 "$tmp/just" "$to/just"
    echo "installed just $version: $to/just"
fi

case ":$PATH:" in
    *":$to:"*) ;;
    *)
        echo
        echo "$to is not on PATH. For this shell:"
        echo "  export PATH=\"$to:\$PATH\""
        ;;
esac
