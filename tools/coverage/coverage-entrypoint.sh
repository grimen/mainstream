#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Coverage container entry point: start the system bus and Avahi, then run the
# command. A container has no init, and nvdsnmos_discovery publishes and
# browses DNS-SD services through the Avahi daemon. Daemons need root; as
# another user the command runs without them.
set -eu

if [ "$(id -u)" -eq 0 ] && command -v avahi-daemon >/dev/null 2>&1; then
    mkdir -p /run/dbus
    if [ ! -S /run/dbus/system_bus_socket ]; then
        rm -f /run/dbus/pid
        dbus-daemon --system --fork
    fi
    avahi-daemon --check 2>/dev/null || avahi-daemon --daemonize --no-chroot --no-rlimits
fi
exec "$@"
