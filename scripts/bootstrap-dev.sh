#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# One-command CPU development setup. Run as your normal user from any directory:
#   sh /path/to/mainstream/scripts/bootstrap-dev.sh
# Nix's official multi-user installer may request sudo once to create /nix.
# Subsequent CPU dependencies are provided by nix develop without sudo.
set -eu

usage() {
    echo "usage: $0 [--check|--help]" >&2
    exit 2
}

mode=install
case "${1:-}" in
    "") ;;
    --check) mode=check ;;
    --help)
        echo "usage: $0 [--check|--help]"
        echo "Install missing Nix and just, then verify the CPU dev shell."
        echo "Run as your normal user; the Nix installer may request sudo once."
        exit 0
        ;;
    *) usage ;;
esac
[ "$#" -le 1 ] || usage

if [ "$(id -u)" -eq 0 ]; then
    echo "Run this script as your normal user, without sudo" >&2
    exit 1
fi

repo_root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)

# Fresh Nix installs are not always on PATH until a new login shell starts.
find_nix() {
    command -v nix >/dev/null 2>&1 && return 0
    for profile in \
        /nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh \
        "$HOME/.nix-profile/etc/profile.d/nix.sh"; do
        if [ -f "$profile" ]; then
            set +u
            # shellcheck disable=SC1090
            . "$profile"
            set -u
            command -v nix >/dev/null 2>&1 && return 0
        fi
    done
    for binary in "$HOME/.nix-profile/bin/nix" /nix/var/nix/profiles/default/bin/nix; do
        if [ -x "$binary" ]; then
            PATH="$(dirname -- "$binary"):$PATH"
            export PATH
            return 0
        fi
    done
    return 1
}

# The official just installer puts the executable in a user-owned directory.
find_just() {
    command -v just >/dev/null 2>&1 && return 0
    if [ -x "$HOME/.local/bin/just" ]; then
        PATH="$HOME/.local/bin:$PATH"
        export PATH
        return 0
    fi
    return 1
}

if [ "$mode" = check ]; then
    missing=0
    find_nix || { echo "missing: nix" >&2; missing=1; }
    find_just || { echo "missing: just" >&2; missing=1; }
    [ "$missing" -eq 0 ] || exit 1
else
    if ! find_nix || ! find_just; then
        command -v curl >/dev/null 2>&1 || { echo "curl is required to bootstrap missing tools" >&2; exit 1; }
    fi
    tmp_dir=$(mktemp -d)
    trap 'rm -rf "$tmp_dir"' EXIT HUP INT TERM

    if ! find_just; then
        command -v bash >/dev/null 2>&1 || { echo "bash is required by the official just installer" >&2; exit 1; }
        echo "Installing just in $HOME/.local/bin"
        curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error \
            https://just.systems/install.sh -o "$tmp_dir/just-install.sh"
        mkdir -p "$HOME/.local/bin"
        bash "$tmp_dir/just-install.sh" --to "$HOME/.local/bin"
        find_just || { echo "just installer finished but just is not executable" >&2; exit 1; }
    fi

    if ! find_nix; then
        echo "Installing Nix from https://nixos.org/nix/install (may request sudo once)"
        curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error \
            https://nixos.org/nix/install -o "$tmp_dir/nix-install.sh"
        sh "$tmp_dir/nix-install.sh" --daemon
        find_nix || { echo "Nix installed but is not on PATH; open a new shell and rerun with --check" >&2; exit 1; }
    fi
fi

nix --version
just --version

# The bootstrap process cannot export NIX_CONFIG or PATH to its parent shell.
# Enable flakes in the user's Nix config so plain `nix develop` works later.
if [ "$mode" = install ]; then
    nix_config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/nix"
    nix_config_file="$nix_config_dir/nix.conf"
    mkdir -p "$nix_config_dir"
    if [ ! -f "$nix_config_file" ] || ! grep -Fqx 'extra-experimental-features = nix-command flakes' "$nix_config_file"; then
        printf '\n# mainstream development shell\nextra-experimental-features = nix-command flakes\n' >> "$nix_config_file"
        echo "Enabled Nix flakes in $nix_config_file"
    fi
fi

# The flake enables all CPU tools, including just and GStreamer plugins.
cd "$repo_root"
nix develop --command sh scripts/check-devshell.sh
echo "CPU development setup: ok"
if [ "$mode" = install ] && [ -t 0 ] && [ -t 1 ]; then
    echo "Entering the CPU development shell"
    exec nix develop
fi
echo "Enter the shell with: cd $repo_root && nix develop"
echo "If nix is not found in this terminal, open a new terminal first."
