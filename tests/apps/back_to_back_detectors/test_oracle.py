import unittest

from run_acceptance import validate_native_output


class NativeOutputOracle(unittest.TestCase):
    def test_accepts_primary_secondary_parent(self):
        output = (
            "Face found for parent object 0x1 (type=Vehicle)\n"
            "Frame Number = 0 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "Frame Number = 1 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "Frame Number = 2 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "End of stream\n"
        )
        validate_native_output(output)

    def test_rejects_eos_only(self):
        with self.assertRaises(AssertionError):
            validate_native_output("End of stream\n")

    def test_rejects_detector_without_parent(self):
        output = (
            "Frame Number = 0 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "Frame Number = 1 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "Frame Number = 2 Vehicle Count = 1 Person Count = 0 Face Count = 1\n"
            "End of stream\n"
        )
        with self.assertRaises(AssertionError):
            validate_native_output(output)

    def test_rejects_secondary_only(self):
        output = (
            "Face found for parent object 0x1 (type=Vehicle)\n"
            "Frame Number = 0 Vehicle Count = 0 Person Count = 0 Face Count = 1\n"
            "Frame Number = 1 Vehicle Count = 0 Person Count = 0 Face Count = 1\n"
            "Frame Number = 2 Vehicle Count = 0 Person Count = 0 Face Count = 1\n"
            "End of stream\n"
        )
        with self.assertRaises(AssertionError):
            validate_native_output(output)


if __name__ == "__main__":
    unittest.main()
