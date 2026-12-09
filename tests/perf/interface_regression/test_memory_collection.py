# SPDX-License-Identifier: Apache-2.0
import unittest

from memory import lifecycle_cycles, require_same_host


class MemoryCollectionTests(unittest.TestCase):
    def test_memory_requires_the_same_host_as_both_cpu_records(self):
        host = {"machine_id_sha256": "a", "cpu": {"model": "191"}}
        records = {"reference": {"host": host}, "candidate": {"host": host}}
        require_same_host(records, host)
        with self.assertRaisesRegex(ValueError, "host differs"):
            require_same_host(records, dict(host, machine_id_sha256="b"))
        records["candidate"] = {"host": dict(host, cpu={"model": "1"})}
        with self.assertRaisesRegex(ValueError, "host differs"):
            require_same_host(records, host)

    def test_expensive_context_lifecycles_are_bounded_and_explicit(self):
        self.assertEqual(lifecycle_cycles("nvds_meta", 2048), 2048)
        self.assertEqual(lifecycle_cycles("nvmot_iou", 2048), 64)
        self.assertEqual(lifecycle_cycles("nvmot_nvdcf", 64), 64)
