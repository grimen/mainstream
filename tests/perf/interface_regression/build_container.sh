#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 2 ]; then echo "usage: $0 REPO OUTPUT" >&2; exit 2; fi
# The archived build.log is this trace: toolchain versions and every compile
# and link command, so the build can be audited without rerunning it.
cc --version
c++ --version
pkg-config --modversion glib-2.0 gstreamer-1.0
set -x
REPO=$1
OUT=$2
DS=/opt/nvidia/deepstream/deepstream
mkdir -p "$OUT/reference" "$OUT/candidate" "$OUT/candidate/iou" "$OUT/candidate/nvdcf"
# The shared clients also name NVIDIA's libnvds_utils (metadata client) and the
# CUDA driver (via the link stub). On the candidate side these empty libraries
# satisfy those names, so a candidate process never loads NVIDIA code; every
# public symbol must come from MainStream. collect_pair.py rejects any candidate
# run that still loads a vendor library.
cc -shared -x c /dev/null -o "$OUT/candidate/libnvds_utils.so"
cc -shared -x c /dev/null -Wl,-soname,libcuda.so.1 -o "$OUT/candidate/libcuda.so.1"
# Both clients use the same public headers, compiler, flags and dependency versions.
# Runtime implementations remain isolated in separate processes.
CFLAGS="-D_GNU_SOURCE -std=gnu11 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -include stdbool.h"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags glib-2.0 gmodule-2.0 gstreamer-1.0) -shared \
 "$REPO/src/libs/nvds_meta/nvds_meta.c" "$REPO/src/libs/nvds_meta/nvds_version.c" \
 $(pkg-config --libs glib-2.0 gmodule-2.0 gstreamer-1.0) -o "$OUT/candidate/libnvds_meta.so"
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -shared "$REPO/src/libs/inferutils/nvdsinfer_dbscan.c" -o "$OUT/candidate/libnvds_inferutils.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags glib-2.0 gmodule-2.0 gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/metadata.c" -L"$DS/lib" -lnvds_meta -lnvds_utils \
 $(pkg-config --libs glib-2.0 gmodule-2.0 gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_metadata"
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" "$REPO/tests/perf/interface_regression/inferutils.c" \
 -L"$DS/lib" -lnvds_inferutils -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_inferutils"
cp "$OUT/reference/interface_metadata" "$OUT/candidate/interface_metadata"
cp "$OUT/reference/interface_inferutils" "$OUT/candidate/interface_inferutils"

# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -shared "$REPO/src/libs/nvds_logger/nvds_logger.c" -o "$OUT/candidate/libnvds_logger.so"
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" "$REPO/tests/perf/interface_regression/logger.c" -L"$DS/lib" -lnvds_logger -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_logger"
cp "$OUT/reference/interface_logger" "$OUT/candidate/interface_logger"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-video-1.0) -shared "$REPO/src/libs/nvdsgst_meta/nvdsgst_meta.c" -L"$OUT/candidate" -lnvds_meta $(pkg-config --libs gstreamer-video-1.0) -o "$OUT/candidate/libnvdsgst_meta.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-video-1.0) "$REPO/tests/perf/interface_regression/gstmeta.c" -L"$DS/lib" -lnvdsgst_meta -lnvds_meta $(pkg-config --libs gstreamer-video-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_gstmeta"
cp "$OUT/reference/interface_gstmeta" "$OUT/candidate/interface_gstmeta"

# shellcheck disable=SC2046
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0 yaml-cpp) -shared "$REPO/src/libs/yml_parser/nvds_yml_parser.cpp" $(pkg-config --libs gstreamer-1.0 yaml-cpp) -o "$OUT/candidate/libnvds_yml_parser.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) "$REPO/tests/perf/interface_regression/yaml.c" -L"$DS/lib" -lnvds_yml_parser $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_yaml"
cp "$OUT/reference/interface_yaml" "$OUT/candidate/interface_yaml"

# Host memory only: compile without HIP/VA feature definitions.
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -pthread -shared "$REPO/src/libs/surface/nvbufsurface.c" -o "$OUT/candidate/libnvbufsurface.so"

# Compile the complete unchanged CPU helper library, including its surface dependency.
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) -shared \
 "$REPO/src/libs/gst_helper/nvmessage.c" "$REPO/src/libs/gst_helper/nvds_latency_meta.c" \
 "$REPO/src/libs/gst_helper/nvevent.c" "$REPO/src/libs/gst_helper/nvquery.c" \
 "$REPO/src/libs/gst_helper/nvdsgst_helper.c" \
 -L"$OUT/candidate" -lnvdsgst_meta -lnvds_meta -lnvbufsurface $(pkg-config --libs gstreamer-1.0) \
 -o "$OUT/candidate/libnvdsgst_helper.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/helper.c" -L"$DS/lib" -lnvdsgst_helper -lnvdsgst_meta -lnvds_meta \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_helper"
cp "$OUT/reference/interface_helper" "$OUT/candidate/interface_helper"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/eventquery.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_eventquery"
cp "$OUT/reference/interface_eventquery" "$OUT/candidate/interface_eventquery"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/audio.c" -Wl,--no-as-needed -L"$DS/lib" -lnvds_meta \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_audio"
cp "$OUT/reference/interface_audio" "$OUT/candidate/interface_audio"

# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" "$REPO/tests/perf/interface_regression/surface.c" \
 -L"$DS/lib" -lnvbufsurface -L/usr/local/cuda/lib64/stubs -lcuda -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_surface"
cp "$OUT/reference/interface_surface" "$OUT/candidate/interface_surface"

c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -shared \
 "$REPO/src/libs/tracker/iou/nvmot_iou.cpp" -o "$OUT/candidate/iou/libnvds_nvmultiobjecttracker.so"
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" \
 "$REPO/tests/perf/interface_regression/iou.cpp" -L"$DS/lib" -lnvds_nvmultiobjecttracker \
 -L/usr/local/cuda/lib64/stubs -lcuda -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_iou"
cp "$OUT/reference/interface_iou" "$OUT/candidate/interface_iou"

# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -pthread -shared \
 "$REPO/src/libs/surftransform/nvbufsurftransform.c" "$REPO/src/libs/surftransform/composite.c" \
 -L"$OUT/candidate" -lnvbufsurface -lm -o "$OUT/candidate/libnvbufsurftransform.so"
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" "$REPO/tests/perf/interface_regression/session.c" \
 -L"$DS/lib" -lnvbufsurftransform -L/usr/local/cuda/lib64/stubs -lcuda \
 -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_session"
cp "$OUT/reference/interface_session" "$OUT/candidate/interface_session"

# Host fallback only; no HIP kernels are built or invoked.
# shellcheck disable=SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -c "$REPO/src/libs/tracker/nvdcf/dcf_hip.c" -o "$OUT/candidate/nvdcf/host.o"
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" -shared \
 "$REPO/src/libs/tracker/nvdcf/nvmot_nvdcf.cpp" "$REPO/src/libs/tracker/nvdcf/dcf.cpp" \
 "$REPO/src/libs/tracker/nvdcf/sv3dt.cpp" "$OUT/candidate/nvdcf/host.o" -lm -ldl \
 -o "$OUT/candidate/nvdcf/libnvds_nvmultiobjecttracker.so"
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" \
 "$REPO/tests/perf/interface_regression/nvdcf_query.cpp" -L"$DS/lib" -lnvds_nvmultiobjecttracker \
 -L/usr/local/cuda/lib64/stubs -lcuda -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_nvdcf_query"
cp "$OUT/reference/interface_nvdcf_query" "$OUT/candidate/interface_nvdcf_query"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) -c \
 "$REPO/src/libs/gstelements/metautils/gstnvdsseimeta.c" -o "$OUT/candidate/sei-c.o"
# shellcheck disable=SC2046
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) -shared \
 "$OUT/candidate/sei-c.o" "$REPO/src/libs/gstelements/metautils/gstnvdsseimeta_cpp.cpp" \
 $(pkg-config --libs gstreamer-1.0) -o "$OUT/candidate/libgstnvdsseimeta.so"
# shellcheck disable=SC2046
c++ -D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/sei.cpp" -Wl,--no-as-needed -L"$DS/lib" -lgstnvdsseimeta \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_sei"
cp "$OUT/reference/interface_sei" "$OUT/candidate/interface_sei"

# Existing native REST reload component, without starting an HTTP server.
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) -shared \
 "$REPO/src/gst-utils/gstnvcustomhelper/gst-nvcustomevent.c" \
 "$REPO/src/gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c" \
 "$REPO/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c" $(pkg-config --libs gstreamer-1.0) \
 -o "$OUT/candidate/libnvdsgst_customhelper.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/reload.c" -L"$DS/lib" -lnvdsgst_customhelper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_reload"
cp "$OUT/reference/interface_reload" "$OUT/candidate/interface_reload"

# Public CPU query and pool workloads, including the SDK pool's own DSO.
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/extra_query.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_extra_query"
cp "$OUT/reference/interface_extra_query" "$OUT/candidate/interface_extra_query"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/pool.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper -lnvdsbufferpool \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_pool"
cp "$OUT/reference/interface_pool" "$OUT/candidate/interface_pool"

# Candidate's frozen buffer-pool ABI lives in its general helper DSO.
ln -s libnvdsgst_helper.so "$OUT/candidate/libnvdsbufferpool.so"
ln -s libnvdsgst_customhelper.so "$OUT/candidate/libgstnvcustomhelper.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/control.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_customhelper -lgstnvcustomhelper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_control"
cp "$OUT/reference/interface_control" "$OUT/candidate/interface_control"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/update_query.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_update_query"
cp "$OUT/reference/interface_update_query" "$OUT/candidate/interface_update_query"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/extension.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_extension"
cp "$OUT/reference/interface_extension" "$OUT/candidate/interface_extension"

# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" $(pkg-config --cflags gstreamer-1.0) \
 "$REPO/tests/perf/interface_regression/caps_event.c" -Wl,--no-as-needed -L"$DS/lib" -lnvdsgst_helper \
 $(pkg-config --libs gstreamer-1.0) -Wl,-rpath,"$DS/lib" -o "$OUT/reference/interface_caps_event"
cp "$OUT/reference/interface_caps_event" "$OUT/candidate/interface_caps_event"

# Standalone eligibility probe, excluded from CPU gates until its device contract
# is resolved. The candidate library is the clean-room encoder.
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0 gstreamer-app-1.0) -shared \
 "$REPO/src/libs/obj_encode/nvds_obj_encode.c" -L"$OUT/candidate" -lnvbufsurface -lnvbufsurftransform -lnvds_meta \
 $(pkg-config --libs gstreamer-1.0 gstreamer-app-1.0 libjpeg) -pthread \
 -Wl,--version-script="$REPO/src/libs/obj_encode/exports.map" \
 -o "$OUT/candidate/libnvds_batch_jpegenc.so"
# shellcheck disable=SC2046,SC2086
cc $CFLAGS -I"$REPO/includes" -I"$REPO/src/apps/common/includes" $(pkg-config --cflags gstreamer-1.0 libjpeg) \
 "$REPO/tests/perf/interface_regression/objenc.c" -L"$DS/lib" -lnvds_batch_jpegenc -lnvbufsurface \
 $(pkg-config --libs gstreamer-1.0 libjpeg) -L/usr/local/cuda/lib64/stubs -lcuda -Wl,-rpath,"$DS/lib" \
 -o "$OUT/reference/interface_objenc"
cp "$OUT/reference/interface_objenc" "$OUT/candidate/interface_objenc"

python3 - "$REPO" "$OUT" <<'PY'
import hashlib
import json
from pathlib import Path
import sys
repo, output = map(Path, sys.argv[1:])
paths = [repo / relative for relative in (
    'src/libs/nvds_meta/nvds_meta.c', 'src/libs/nvds_meta/nvds_version.c',
    'src/libs/inferutils/nvdsinfer_dbscan.c', 'src/libs/nvds_logger/nvds_logger.c',
    'src/libs/nvdsgst_meta/nvdsgst_meta.c', 'src/libs/yml_parser/nvds_yml_parser.cpp',
    'src/libs/gst_helper/nvmessage.c', 'src/libs/gst_helper/nvds_latency_meta.c',
    'src/libs/gst_helper/nvevent.c', 'src/libs/gst_helper/nvquery.c',
    'src/libs/gst_helper/nvdsgst_helper.c',
    'src/libs/nvds_rest_server/nvds_reload_events.c',
    'src/libs/gstelements/metautils/gstnvdsseimeta.c', 'src/libs/gstelements/metautils/gstnvdsseimeta_cpp.cpp',
    'src/gst-utils/gstnvcustomhelper/gst-nvcustomevent.c',
    'src/gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c',
    'src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c',
    'src/gst-utils/gstnvcustomhelper/gst-nvcustomevent.h',
    'src/gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.h',
    'src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.h',
    'src/gst-utils/gstnvdscustomhelper/gst-nvdscommonconfig.h',
    'src/apps/common/includes/deepstream_perf.h',
    'src/apps/common/includes/deepstream_config.h',
    'src/libs/tracker/iou/nvmot_iou.cpp', 'src/libs/tracker/mot_common.h',
    'src/libs/tracker/nvdcf/nvmot_nvdcf.cpp', 'src/libs/tracker/nvdcf/dcf.cpp',
    'src/libs/tracker/nvdcf/dcf_hip.c', 'src/libs/tracker/nvdcf/sv3dt.cpp',
    'src/libs/surftransform/nvbufsurftransform.c', 'src/libs/surftransform/composite.c',
    'src/libs/obj_encode/nvds_obj_encode.c', 'src/libs/obj_encode/exports.map',
    'src/libs/surface/nvbufsurface.c', 'src/libs/surface/nvbufsurface_priv.h',
    'src/libs/surface/nvbufsurface_va.h')]
paths += list((repo / 'includes').glob('*.h'))
paths += list((repo / 'src/libs/surftransform').glob('*.h'))
paths += list((repo / 'src/libs/tracker/nvdcf').glob('*.h'))
paths += list((repo / 'tests/perf/interface_regression').glob('*.c'))
paths += list((repo / 'tests/perf/interface_regression').glob('*.cpp'))
paths += list((repo / 'tests/perf/interface_regression').glob('*.h'))
paths += [repo / 'tests/perf/interface_regression/build_container.sh']
closure = {str(p.relative_to(repo)): hashlib.sha256(p.read_bytes()).hexdigest()
           for p in sorted(paths)}
(output / 'source-manifest.json').write_text(json.dumps(closure, indent=2) + '\n')
PY
