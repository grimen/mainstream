# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #446 probe oracles for the remaining unmodified upstream apps."""

import pathlib

from run_pyds_extended_samples import APP_PROBES, assert_app_output


def main():
    compile((pathlib.Path(__file__).parent / "pyds_runtime_hook.py").read_text(), "hook.py", "exec")
    assert len(APP_PROBES) == 11, "all non-test1–4 apps need probe oracles"
    for app, probe in APP_PROBES.items():
        assert probe, app
        try:
            assert_app_output(app, "End-of-stream\n")
        except AssertionError:
            pass
        else:
            raise AssertionError(f"{app} accepted EOS without its probe output")
    assert_app_output(
        "deepstream-custom-binding-test",
        "custom meta structId:: 37\ncustom meta msg:: test message 37\nEnd-of-stream\n",
    )
    assert_app_output(
        "deepstream-demux-multi-in-multi-out",
        "Frame Number= 37 Number of Objects= 0\nEnd-of-stream\n",
    )
    assert_app_output(
        "runtime_source_add_delete",
        "Calling Start 2\nCalling Stop 2\nAll sources stopped quitting\n",
    )
    assert_app_output(
        "runtime_source_add_delete", "Calling Start 2\nCalling Stop 2\nEnd-of-stream\n"
    )
    assert_app_output("runtime_source_add_delete", "Calling Start 2\nCalling Stop 2\nExiting app\n")
    for output in (
        "Calling Start 2\nEnd-of-stream\n",
        "Calling Start 2\nCalling Stop 2\n",
        "Calling Start 2\nCalling Stop 2\nEnd-of-stream\nTraceback\n",
    ):
        try:
            assert_app_output("runtime_source_add_delete", output)
        except AssertionError:
            pass
        else:
            raise AssertionError(f"accepted incomplete source lifecycle: {output}")
    print("extended Python app probe assertions passed")


if __name__ == "__main__":
    main()
