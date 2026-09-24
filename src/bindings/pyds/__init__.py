"""Import-compatible pyds name for the supported pyds_lite API subset.

The official pyds wheel is a separate pybind implementation. Here both names
must resolve to one module so metadata classes, native pointer views, and the
user-meta callback registry cannot diverge. APIs outside pyds_lite are not
implemented; see docs/research/contracts/pyds_lite.pyi for the target surface.
"""

import sys as _sys
import pyds_lite as _pyds_lite

_sys.modules[__name__] = _pyds_lite
