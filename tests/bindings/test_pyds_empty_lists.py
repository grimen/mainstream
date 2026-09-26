# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Upstream sample loops use `while l_obj is not None` for empty GLists."""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402


def main():
    batch = pyds.NvDsBatchMeta(1)
    assert batch.frame_meta_list is None
    assert batch.batch_user_meta_list is None
    frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
    assert frame.obj_meta_list is None
    assert frame.display_meta_list is None
    assert frame.frame_user_meta_list is None
    pyds.nvds_add_frame_meta_to_batch(batch, frame)
    assert batch.frame_meta_list is not None
    obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
    assert obj.classifier_meta_list is None
    assert obj.obj_user_meta_list is None
    batch.destroy()
    print("pyds empty GList semantics passed")


if __name__ == "__main__":
    main()
