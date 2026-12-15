# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

ARG ROCM_IMAGE=rocm/dev-ubuntu-24.04:7.2

FROM ${ROCM_IMAGE} AS build
SHELL ["/bin/bash", "-o", "pipefail", "-c"]
ENV DEBIAN_FRONTEND=noninteractive
WORKDIR /src
COPY scripts/install-cpu-deps.sh scripts/install-amd-build-deps.sh /src/scripts/
RUN sh scripts/install-cpu-deps.sh
RUN sh scripts/install-amd-build-deps.sh
COPY . /src
RUN cmake -B build -S src \
        -DCMAKE_BUILD_TYPE=Release \
        -DMAINSTREAM_BUILD_TESTS=OFF \
        -DCMAKE_HIP_COMPILER=/opt/rocm/lib/llvm/bin/clang++ \
        -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
        -DCMAKE_HIP_ARCHITECTURES="gfx1100;gfx1103" \
        -DCMAKE_INSTALL_PREFIX=/opt/mainstream && \
    cmake --build build --target mainstream_runtime -j"$(nproc)"
RUN cmake --install build && \
    python3 -m pip wheel --no-deps --no-build-isolation packaging/pyds \
        --wheel-dir /opt/mainstream/wheels && \
    python3 -m pip wheel --no-deps . --wheel-dir /opt/mainstream/wheels && \
    install -d /opt/mainstream/share/licenses && \
    install -m644 LICENSE NOTICE THIRD_PARTY_LICENSES.txt \
        /opt/mainstream/share/licenses/

FROM ${ROCM_IMAGE} AS runtime
SHELL ["/bin/bash", "-o", "pipefail", "-c"]
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
        ca-certificates \
        curl \
        gstreamer1.0-tools \
        gstreamer1.0-plugins-base \
        gstreamer1.0-plugins-good \
        gstreamer1.0-plugins-bad \
        gstreamer1.0-plugins-ugly \
        gstreamer1.0-libav \
        libgstrtspserver-1.0-0 \
        gir1.2-gst-rtsp-server-1.0 \
        libglib2.0-0t64 \
        libavahi-client3 \
        libyaml-cpp0.8 \
        libjpeg8 \
        libturbojpeg \
        libtiff6 \
        librdkafka1 \
        libhiredis1.1.0 \
        libjsoncpp25 \
        libjson-c5 \
        libjson-glib-1.0-0 \
        libjansson4 \
        libcurl4t64 \
        libssl3t64 \
        libmosquitto1 \
        librabbitmq4 \
        libprotobuf-c1 \
        libfreetype6 \
        libfontconfig1 \
        libcairo2 \
        libopencv-core406t64 \
        libopencv-imgproc406t64 \
        libopencv-imgcodecs406t64 \
        libopencv-video406t64 \
        libva2 \
        libva-drm2 \
        mesa-va-drivers \
        migraphx \
        python3 \
        python3-gi \
        python3-numpy \
        python3-pip && \
    rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/mainstream/ /opt/mainstream/
COPY --from=build /src/src/bindings/ /opt/mainstream/python/
COPY --from=build /src/scripts/ /opt/mainstream/scripts/
RUN python3 -m pip install --no-deps --no-index --break-system-packages \
    /opt/mainstream/wheels/*.whl
ENV PATH=/opt/mainstream/bin:$PATH \
    GST_PLUGIN_PATH=/opt/mainstream/lib/gst-plugins \
    LD_LIBRARY_PATH=/opt/mainstream/lib:/opt/rocm/lib \
    PYTHONPATH=/opt/mainstream/python \
    MAINSTREAM_ROOT=/opt/mainstream
LABEL org.opencontainers.image.title="mainstream" \
      org.opencontainers.image.description="DeepStream-compatible video analytics on AMD ROCm" \
      org.opencontainers.image.source="https://github.com/grimen/mainstream" \
      org.opencontainers.image.licenses="Apache-2.0"
WORKDIR /work
CMD ["gst-inspect-1.0", "nvstreammux"]
