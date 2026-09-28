"""Contract checks for the CPU CI test partition."""

import unittest

from check_ctest_groups import validate


def entry(name, *labels):
    return {"name": name, "properties": [{"name": "LABELS", "value": list(labels)}]}


class TestCTestGroups(unittest.TestCase):
    def test_each_cpu_group_is_covered(self):
        tests = [
            entry("unit", "ci-unit"),
            entry("conformance", "ci-conformance"),
            entry("native_sample", "ci-native-samples"),
            entry("python_sample", "ci-python-samples"),
            entry("service_maker_sample", "ci-service-maker-samples"),
            entry("bindings", "ci-bindings"),
            entry("parity", "ci-cpu-parity"),
            entry("gpu", "ci-hardware", "hardware"),
        ]
        self.assertEqual(validate(tests), [])

    def test_unclassified_test_fails(self):
        self.assertIn("unclassified", " ".join(validate([entry("unclassified")])))

    def test_overlapping_cpu_groups_fail(self):
        errors = validate([entry("overlap", "ci-unit", "ci-native-samples")])
        self.assertIn("overlap", " ".join(errors))

    def test_hardware_cannot_run_in_cpu_group(self):
        errors = validate([entry("gpu", "ci-hardware", "ci-unit")])
        self.assertIn("gpu", " ".join(errors))

    def test_hardware_marker_cannot_be_labeled_as_cpu(self):
        errors = validate([entry("gpu", "hardware", "ci-unit")])
        self.assertIn("gpu", " ".join(errors))


if __name__ == "__main__":
    unittest.main()
