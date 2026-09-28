# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Unmodified custom-binding sample contract: payload survives a buffer copy."""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402


def main():
    original = pyds._test_gst_buffer_with_batch(1)
    copied = None
    try:
        batch = pyds.gst_buffer_get_nvds_batch_meta(original)
        frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
        pyds.nvds_add_frame_meta_to_batch(batch, frame)
        pyds.nvds_acquire_meta_lock(batch)
        try:
            user = pyds.nvds_acquire_user_meta_from_pool(batch)
            data = pyds.alloc_custom_struct(user)
            data.message = "test message 37"
            data.structId = 37
            data.sampleInt = 38
            user.user_meta_data = data
            user.base_meta.meta_type = pyds.NvDsMetaType.NVDS_USER_META
            pyds.nvds_add_user_meta_to_frame(frame, user)
        finally:
            pyds.nvds_release_meta_lock(batch)

        copied = pyds._test_gst_buffer_copy(original)
        other_batch = pyds.gst_buffer_get_nvds_batch_meta(copied)
        other_frame = pyds.NvDsFrameMeta.cast(other_batch.frame_meta_list.data)
        other_user = pyds.NvDsUserMeta.cast(other_frame.frame_user_meta_list.data)
        other = pyds.CustomDataStruct.cast(other_user.user_meta_data)
        assert pyds.get_ptr(other) != pyds.get_ptr(data)
        assert (other.structId, other.sampleInt) == (37, 38)
        assert pyds.get_string(other.message) == "test message 37"
        pyds._test_gst_buffer_unref(original)
        original = None
        assert pyds.get_string(other.message) == "test message 37"
    finally:
        if copied:
            pyds._test_gst_buffer_unref(copied)
        if original:
            pyds._test_gst_buffer_unref(original)
    print("pyds custom user meta copy/release passed")


if __name__ == "__main__":
    main()
