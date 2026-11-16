#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

export DEBIAN_FRONTEND=noninteractive
apt-get install -y -qq \
    migraphx-dev libva-dev libdrm-dev libssl-dev libcurl4-openssl-dev \
    libjsoncpp-dev libjson-glib-dev libprotobuf-c-dev librabbitmq-dev \
    libmosquitto-dev libfreetype-dev libfontconfig-dev libcairo2-dev \
    libgstrtspserver-1.0-dev libopencv-core-dev libopencv-imgproc-dev \
    libopencv-imgcodecs-dev libopencv-video-dev libavahi-client-dev
rm -rf /var/lib/apt/lists/*
