/* SPDX-License-Identifier: Apache-2.0 */
/* GstNvDsBufferPool lives in src/libs/gst_helper/nvdsgst_helper.c because
 * abi/gst_helper.sym (#32) froze gst_nvds_buffer_pool_{new,get_type} there.
 * Relocating the type to libnvdsbufferpool needs an A8 abi-bump. */
typedef int nvds_bufferpool_in_gst_helper;
