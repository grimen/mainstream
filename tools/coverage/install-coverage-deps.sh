#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Packages the coverage container needs on top of scripts/install-cpu-deps.sh
# and scripts/install-amd-build-deps.sh (Ubuntu 24.04, run as root):
#   libucx-dev     pkg-config ucx, so nvdsucx builds its UCX transport
#   avahi-daemon   an mDNS daemon for nvdsnmos_discovery (start it with
#                  tools/coverage/coverage-entrypoint.sh)
#   gcovr onnx numpy<2  the report and the ONNX fixtures
set -eu

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends libucx-dev avahi-daemon
rm -rf /var/lib/apt/lists/*
python3 -m pip install --break-system-packages gcovr==8.8 onnx==1.23.0 "numpy<2"
