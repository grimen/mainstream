/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * Gate for test-only GStreamer stub plugins. A stub registers real element
 * names (h264parse, nvdslogger, ...), so it may register them only for the
 * test that asked for it: MAINSTREAM_GST_TEST_STUBS=1 and a private
 * GST_REGISTRY. Any other scan that reaches the file, such as GST_PLUGIN_PATH
 * over the whole build tree or the user's default registry, sees a plugin
 * without elements. tests/tools/gst_test_stubs checks this.
 */
#ifndef MAINSTREAM_TESTS_GST_TEST_STUB_H
#define MAINSTREAM_TESTS_GST_TEST_STUB_H

#include <glib.h>

static inline gboolean mainstream_gst_test_stub_enabled(void)
{
    const gchar *registry = g_getenv("GST_REGISTRY");
    return g_strcmp0(g_getenv("MAINSTREAM_GST_TEST_STUBS"), "1") == 0 && registry != NULL &&
           registry[0] != '\0';
}

#endif
