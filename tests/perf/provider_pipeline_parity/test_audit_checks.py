# SPDX-License-Identifier: Apache-2.0
import ast
import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from audit_checks import (
    AuditError,
    archived_path,
    closure_differences,
    commit_closure,
    declared_seconds,
    option_value,
    require,
    require_at,
    resolve_commit,
)

HERE = Path(__file__).resolve().parent
GATES = ("audit_final.py", "audit_capacity.py", "execute_final.py", "n16_capacity.py")


def digests(root):
    return {
        str(path.relative_to(root)): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in sorted(root.rglob("*"))
        if path.is_file() and ".git" not in path.parts
    }


class AuditCheckTests(unittest.TestCase):
    def test_failed_requirement_raises_even_when_assertions_are_compiled_out(self):
        program = (
            "import sys; sys.path.insert(0, sys.argv[1])\n"
            "from audit_checks import AuditError, require\n"
            "assert False, 'assert statements must be disabled in this interpreter'\n"
            "try:\n"
            "    require(False, 'digest mismatch')\n"
            "except AuditError as error:\n"
            "    print('raised:', error)\n"
        )
        result = subprocess.run(
            [sys.executable, "-O", "-c", program, str(HERE)], capture_output=True, text=True
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "raised: digest mismatch")
        require(True, "a satisfied requirement is silent")

    def test_audit_and_gate_scripts_contain_no_assert_statement(self):
        for name in GATES:
            tree = ast.parse((HERE / name).read_text())
            lines = [node.lineno for node in ast.walk(tree) if isinstance(node, ast.Assert)]
            self.assertEqual(lines, [], name)

    def test_follow_up_duration_comes_from_the_recorded_command(self):
        self.assertEqual(
            declared_seconds(["followups.py", "--kind", "loop", "--seconds", "75"]), 75
        )
        self.assertEqual(declared_seconds(["followups.py", "--seconds=15"]), 15)
        self.assertEqual(declared_seconds(["followups.py", "--kind", "overlap"]), 20)
        for command in (
            ["followups.py", "--seconds"],
            ["followups.py", "--seconds", "0"],
            ["followups.py", "--seconds", "soon"],
            ["followups.py", "--seconds", "15", "--seconds", "900"],
        ):
            with self.assertRaises(AuditError):
                declared_seconds(command)

    def test_recorded_option_must_be_present_exactly_once(self):
        self.assertEqual(
            option_value(["x.py", "--root", "/lab/run/case"], "--root"), "/lab/run/case"
        )
        for command in (["x.py"], ["x.py", "--root"], ["x.py", "--root", "/a", "--root", "/b"]):
            with self.assertRaises(AuditError):
                option_value(command, "--root")

    def test_native_paths_map_into_the_archive_only_below_the_native_root(self):
        self.assertEqual(
            archived_path("/lab/run/finite-r1/amd/n1/finite.log", "/lab/run"),
            "finite-r1/amd/n1/finite.log",
        )
        for native in ("/lab/other/finite.log", "/lab/run/../other/x", "relative/finite.log"):
            with self.assertRaises(AuditError):
                archived_path(native, "/lab/run")

    def test_digest_present_elsewhere_does_not_satisfy_the_expected_path(self):
        members = {"case/bin/e2e_bench": "good", "unrelated/copy": "expected"}
        require_at(members, "case/bin/e2e_bench", "good")
        with self.assertRaises(AuditError):
            require_at(members, "case/bin/e2e_bench", "expected", "binary")
        with self.assertRaises(AuditError):
            require_at(members, "case/bin/provider_bench", "good", "binary")

    def test_runtime_commit_is_resolved_and_compared_with_the_measured_sources(self):
        with tempfile.TemporaryDirectory() as name:
            checkout = Path(name) / "checkout"
            (checkout / "src/lib").mkdir(parents=True)
            (checkout / "src/lib/impl.c").write_text("measured\n")
            (checkout / "includes").mkdir()
            (checkout / "includes/public.h").write_text("contract\n")
            (checkout / "docs.md").write_text("outside the declared trees\n")
            git = [
                "git",
                "-C",
                str(checkout),
                "-c",
                "user.name=t",
                "-c",
                "user.email=t@example.com",
            ]
            subprocess.run([*git, "init", "-q"], check=True)
            subprocess.run([*git, "add", "."], check=True)
            subprocess.run([*git, "commit", "-q", "-m", "measured"], check=True)
            measured = digests(checkout)
            measured.pop("docs.md")
            (checkout / "src/lib/impl.c").write_text("later\n")
            subprocess.run([*git, "commit", "-q", "-am", "later"], check=True)

            first = resolve_commit(checkout, "HEAD~1")
            self.assertRegex(first, "^[0-9a-f]{40,64}$")
            self.assertIsNone(resolve_commit(checkout, "0123456789abcdef"))
            trees = ("src", "includes")
            self.assertEqual(
                closure_differences(measured, commit_closure(checkout, first, trees, digests)), []
            )
            later = commit_closure(checkout, resolve_commit(checkout, "HEAD"), trees, digests)
            self.assertEqual(closure_differences(measured, later), ["src/lib/impl.c"])
            self.assertEqual(
                closure_differences(measured, {**later, "src/new.c": "x"}),
                ["src/lib/impl.c", "src/new.c"],
            )


if __name__ == "__main__":
    unittest.main()
