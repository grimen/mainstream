# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #446: each app's probe must print its own metadata, not just EOS."""

from run_pyds_upstream_samples import assert_probe_output


def main():
    examples = {
        1: "Frame Number=37 Number of Objects=2 Vehicle_count=1 Person_count=1",
        2: "Frame Number=37 Number of Objects=2 Vehicle_count=1 Person_count=1",
        3: "Frame Number= 37 Number of Objects= 2 Vehicle_count= 1 Person_count= 1",
        4: "Frame Number = 37 Vehicle Count = 1 Person Count = 1",
    }
    for number, line in examples.items():
        assert_probe_output(number, line + "\nEnd-of-stream\n")
        for bad in ("Frame Number=37\nEnd-of-stream\n", "End-of-stream\n"):
            try:
                assert_probe_output(number, bad)
            except AssertionError:
                pass
            else:
                raise AssertionError(f"test{number} accepted output without key counts")
    print("upstream probe output assertions passed")


if __name__ == "__main__":
    main()
