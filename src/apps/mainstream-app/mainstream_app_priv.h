/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_APP_PRIV_H
#define MAINSTREAM_APP_PRIV_H

#include <glib.h>

G_BEGIN_DECLS

/* Load a deepstream-app YAML config into kf (group → key → value). */
gboolean ms_app_yaml_load(const char *path, GKeyFile *kf, GError **error);

G_END_DECLS

#endif
