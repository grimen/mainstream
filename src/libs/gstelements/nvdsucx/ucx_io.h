/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSUCX_IO_H
#define GST_NVDSUCX_IO_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct NvDsUcxIO NvDsUcxIO;

gboolean nvds_ucx_have_ucx(void);

/* Server listen (UCX if built, else host TCP), accepting 1-4 clients. */
NvDsUcxIO *nvds_ucx_io_listen(const char *addr, guint port, guint num_conns, GError **err);
/* Client connect with retries. */
NvDsUcxIO *nvds_ucx_io_connect(const char *addr, guint port, GError **err);

gboolean nvds_ucx_io_wait_connected(NvDsUcxIO *io, gint timeout_ms, GError **err);
gboolean nvds_ucx_io_send(NvDsUcxIO *io, const void *buf, gsize n, GError **err);
gboolean nvds_ucx_io_recv(NvDsUcxIO *io, void *buf, gsize n, GError **err);
const char *nvds_ucx_io_backend(NvDsUcxIO *io);
/* Make a blocked or later accept/send/recv fail promptly (element unlock),
 * until nvds_ucx_io_resume(). */
void nvds_ucx_io_interrupt(NvDsUcxIO *io);
void nvds_ucx_io_resume(NvDsUcxIO *io);
gboolean nvds_ucx_io_interrupted(NvDsUcxIO *io);
void nvds_ucx_io_close(NvDsUcxIO *io);

G_END_DECLS

#endif
