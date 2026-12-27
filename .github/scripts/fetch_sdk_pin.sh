#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Fetch the upstream commit that tests/fixtures/sdk_apps/catalog.json pins. CI
# checks out one commit, so the pin is not in the clone.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
pin=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["source_revision"])' \
    "$ROOT/tests/fixtures/sdk_apps/catalog.json")
git -C "$ROOT" cat-file -e "$pin^{commit}" 2>/dev/null ||
    git -C "$ROOT" fetch --quiet --depth=1 origin "$pin"
