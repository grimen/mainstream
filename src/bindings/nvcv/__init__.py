# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Legacy nvcv alias (from nvcv import Tensor) over portable cvcuda."""

from cvcuda import Tensor, TensorLayout, Type, as_tensor

__all__ = ("Tensor", "TensorLayout", "Type", "as_tensor")
