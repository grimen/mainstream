/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Private build of the encoder for test_obj_encode_va, so -Wl,--wrap reaches
 * its GStreamer and surface calls. The fault test's force-included hooks are
 * a property of nvds_obj_encode.c in this directory; including the source
 * here keeps them out of this build. */
#include "nvds_obj_encode.c"
