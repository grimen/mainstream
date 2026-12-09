# SPDX-License-Identifier: Apache-2.0
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


@unittest.skipUnless(
    Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file(), "HIP headers required"
)
class InteropObserverTests(unittest.TestCase):
    def test_va_results_survive_a_locally_loaded_provider(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "fake.c").write_text("""
#include <va/va.h>
VAStatus vaSyncSurface(VADisplay d, VASurfaceID s) { (void)d; return s ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_SURFACE; }
""")
            (root / "entry.c").write_text("""
#include <va/va.h>
VAStatus call_sync(unsigned id) { return vaSyncSurface((VADisplay)1, id); }
""")
            (root / "main.c").write_text("""
#include <assert.h>
#include <dlfcn.h>
#include <va/va.h>
int main(int argc, char **argv) {
    assert(argc==2); void *m=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL); assert(m);
    VAStatus (*call)(unsigned)=dlsym(m,"call_sync"); assert(call);
    for(unsigned i=0;i<36;++i) {
        assert(call(1)==VA_STATUS_SUCCESS);
        assert(call(0)==VA_STATUS_ERROR_INVALID_SURFACE);
    }
    /* Keep the provider loaded until the observer reports call-site metadata. */
    return 0;
}
""")
            flags = ["cc", "-std=c11", "-O2"]
            subprocess.run(
                [
                    *flags,
                    "-shared",
                    "-fPIC",
                    str(root / "fake.c"),
                    str(root / "entry.c"),
                    "-Wl,-soname,libva.so.2",
                    "-o",
                    str(root / "libva.so.2"),
                ],
                check=True,
            )
            subprocess.run(
                [*flags, str(root / "main.c"), "-ldl", "-o", str(root / "main")], check=True
            )
            subprocess.run(
                [
                    *flags,
                    "-shared",
                    "-fPIC",
                    "-D__HIP_PLATFORM_AMD__=1",
                    "-I/opt/rocm/include",
                    str(Path(__file__).with_name("interop_observer.c")),
                    "-ldl",
                    "-lpthread",
                    "-o",
                    str(root / "observer.so"),
                ],
                check=True,
            )
            result = subprocess.run(
                [str(root / "main"), str(root / "libva.so.2")],
                env={**os.environ, "LD_PRELOAD": str(root / "observer.so")},
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            records = [
                json.loads(s[len("SYNC_OBSERVER ") :])
                for s in result.stderr.splitlines()
                if s.startswith("SYNC_OBSERVER ")
            ]
            self.assertEqual(len(records), 1)
            self.assertEqual(records[0]["overflow"], 0)
            rows = [r for r in records[0]["rows"] if r["api"] == "va-surface"]
            self.assertEqual(sum(r["calls"] for r in rows), 72)
            self.assertEqual(sum(r["failures"] for r in rows), 36)
            self.assertTrue(all(r["elapsed_ns"] > 0 for r in rows))


if __name__ == "__main__":
    unittest.main()
