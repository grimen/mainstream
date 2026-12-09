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
class SyncObserverTests(unittest.TestCase):
    def test_observer_preserves_results_and_counts_concurrent_calls(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "fake.c").write_text("""
#include <hip/hip_runtime_api.h>
hipError_t hipDeviceSynchronize(void) { return hipErrorInvalidValue; }
hipError_t hipStreamSynchronize(hipStream_t stream) {
    return stream ? hipErrorNotReady : hipSuccess;
}
""")
            (root / "main.c").write_text("""
#include <assert.h>
#include <pthread.h>
#include <hip/hip_runtime_api.h>
static void *worker(void *ignored) {
    (void)ignored;
    for (unsigned i=0; i<12; ++i) {
        assert(hipDeviceSynchronize() == hipErrorInvalidValue);
        assert(hipStreamSynchronize(0) == hipSuccess);
        assert(hipStreamSynchronize((hipStream_t)1) == hipErrorNotReady);
    }
    return 0;
}
int main(void) {
    pthread_t threads[3];
    for (unsigned i=0; i<3; ++i) assert(!pthread_create(&threads[i],0,worker,0));
    for (unsigned i=0; i<3; ++i) assert(!pthread_join(threads[i],0));
}
""")
            flags = ["cc", "-std=c11", "-O2", "-D__HIP_PLATFORM_AMD__=1", "-I/opt/rocm/include"]
            subprocess.run(
                [*flags, "-shared", "-fPIC", str(root / "fake.c"), "-o", str(root / "libfake.so")],
                check=True,
            )
            subprocess.run(
                [
                    *flags,
                    str(root / "main.c"),
                    "-L" + str(root),
                    "-Wl,-rpath," + str(root),
                    "-lfake",
                    "-lpthread",
                    "-o",
                    str(root / "main"),
                ],
                check=True,
            )
            observer = Path(__file__).with_name("sync_observer.c")
            subprocess.run(
                [
                    *flags,
                    "-shared",
                    "-fPIC",
                    str(observer),
                    "-ldl",
                    "-lpthread",
                    "-o",
                    str(root / "observer.so"),
                ],
                check=True,
            )
            result = subprocess.run(
                [str(root / "main")],
                env={**os.environ, "LD_PRELOAD": str(root / "observer.so")},
                capture_output=True,
                text=True,
                check=True,
            )
            records = [
                json.loads(line[len("SYNC_OBSERVER ") :])
                for line in result.stderr.splitlines()
                if line.startswith("SYNC_OBSERVER ")
            ]
            self.assertEqual(len(records), 1)
            self.assertEqual(records[0]["overflow"], 0)
            device = [r for r in records[0]["rows"] if r["api"] == "device"]
            stream = [r for r in records[0]["rows"] if r["api"] == "stream"]
            self.assertEqual(sum(r["calls"] for r in device), 36)
            self.assertEqual(sum(r["failures"] for r in device), 36)
            self.assertEqual(sum(r["calls"] for r in stream), 72)
            self.assertEqual(sum(r["failures"] for r in stream), 36)
            self.assertEqual(sum(r["default_stream"] for r in stream), 36)
            self.assertTrue(all(r["elapsed_ns"] > 0 for r in records[0]["rows"]))


if __name__ == "__main__":
    unittest.main()
