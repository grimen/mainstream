// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// A plugin with no custom factory (plugin.h DS_CUSTOM_PLUGIN_DEFINE alone).
#include "plugin.h"

DS_CUSTOM_PLUGIN_DEFINE(sm_test_plugin_only, "a plugin without a factory", "0.1", "LGPL")
