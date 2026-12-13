# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Sample hooks stay active across the sample's own Gst.init.

The harness bootstrap runs the hooks first and the sample calls Gst.init
afterwards. gst-python's Gst overrides (installed in a DeepStream Python
environment) replace every Gst method with a NotInitialized stub until
Gst.init and set the real methods back inside it. Each case runs a hook in
that order, in a child process, and checks that after Gst.init the hook's
replacements are still in place and reach the real GStreamer methods.

The stub behaviour is also reproduced on a plain class, so the contract is
checked where gst-python is not installed.
"""

import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent

CHILD = r"""
import os, runpy, sys
sys.path.insert(0, os.environ["HOOK_DIR"])
import gi
gi.require_version("Gst", "1.0")
from gi.repository import Gst
for hook in os.environ["HOOKS"].split(os.pathsep):
    runpy.run_path(hook)
Gst.init(None)
made = Gst.ElementFactory.make("nveglglessink", "nvvideo-renderer")
print("renderer", made.get_factory().get_name() if made else None)
pipeline = Gst.Pipeline.new("order")
print("set_state", pipeline.set_state(Gst.State.NULL).value_nick)
"""


def run_child(hooks, extra):
    env = dict(os.environ)
    env.update(extra)
    env["HOOK_DIR"] = str(HERE)
    env["HOOKS"] = os.pathsep.join(str(HERE / h) for h in hooks)
    done = subprocess.run(
        [sys.executable, "-c", CHILD],
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )
    return done.returncode, done.stdout + done.stderr


def check_hooks_survive_init():
    with tempfile.TemporaryDirectory() as tmp:
        cases = [
            # The opticalflow hook wraps Pipeline.set_state.
            (
                ["pyds_probe_meta_hook.py"],
                {"MAINSTREAM_PYDS_PROBE_META": "opticalflow", "MAINSTREAM_PYDS_FLOW_DIR": tmp},
                None,
            ),
            # These swap the EGL renderer for a fakesink.
            (
                ["pyds_probe_meta_hook.py"],
                {"MAINSTREAM_PYDS_PROBE_META": "imagedata", "MAINSTREAM_PYDS_FLOW_DIR": tmp},
                "fakesink",
            ),
            (["pyds_runtime_hook.py"], {}, "fakesink"),
        ]
        for hooks, extra, renderer in cases:
            code, output = run_child(hooks, extra)
            assert code == 0, f"{hooks} {extra}: exit {code}\n{output}"
            assert "set_state success" in output, f"{hooks}: Pipeline.set_state\n{output}"
            if renderer:
                assert f"renderer {renderer}" in output, f"{hooks}: make not hooked\n{output}"


def check_stub_then_real():
    sys.path.insert(0, str(HERE))
    import pyds_gst_patch
    from gi.repository import Gst

    def stub(*_args):
        raise RuntimeError("not initialized")

    class Base:
        def method(self, value):
            return ("real", value)

    class Own(Base):
        pass

    real = Base.method
    Base.method = stub
    Own.own = stub
    calls = []
    method = pyds_gst_patch.original(Own, "method")
    own = pyds_gst_patch.original(Own, "own")

    def wrapped_method(self, value):
        calls.append(value)
        return method(self, value)

    def wrapped_own(self, value):
        calls.append(value)
        return own(self, value)

    pyds_gst_patch.replace(Own, "method", wrapped_method)
    pyds_gst_patch.replace(Own, "own", wrapped_own)
    # What gst-python's Gst.init does: put the real methods back on the
    # classes, here over the replacement of Own.own.
    Base.method = real
    Own.own = real
    Gst.init(None)
    assert Own().method(1) == ("real", 1)
    assert Own().own(2) == ("real", 2)
    assert calls == [1, 2], calls
    # Without the overrides Gst.init changes nothing; each call wraps once.
    Gst.init(None)
    assert Own().method(3) == ("real", 3)
    assert calls == [1, 2, 3], calls
    # A second hook replacing the same method wraps the first one.
    first = pyds_gst_patch.original(Own, "method")

    def outer(self, value):
        calls.append(("outer", value))
        return first(self, value)

    pyds_gst_patch.replace(Own, "method", outer)
    Gst.init(None)
    assert Own().method(4) == ("real", 4)
    assert calls[-2:] == [("outer", 4), 4], calls


def main():
    check_stub_then_real()
    check_hooks_survive_init()
    print("sample hooks survive Gst.init")


if __name__ == "__main__":
    main()
