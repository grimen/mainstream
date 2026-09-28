"""Fail when a configured CTest escapes the CPU/AMD CI partition."""

import argparse
import json
import subprocess
import sys

CPU_GROUPS = (
    "ci-unit",
    "ci-conformance",
    "ci-native-samples",
    "ci-python-samples",
    "ci-service-maker-samples",
    "ci-bindings",
    "ci-cpu-parity",
)
ALL_GROUPS = (*CPU_GROUPS, "ci-hardware")


def validate(tests):
    errors = []
    seen = {group: 0 for group in CPU_GROUPS}
    for test in tests:
        labels = next(
            (prop["value"] for prop in test.get("properties", []) if prop["name"] == "LABELS"),
            [],
        )
        groups = set(labels).intersection(ALL_GROUPS)
        if len(groups) != 1:
            errors.append(f"{test['name']}: expected one CI group, found {sorted(groups)}")
        elif (group := next(iter(groups))) in seen:
            seen[group] += 1
        if "hardware" in labels and "ci-hardware" not in groups:
            errors.append(f"{test['name']}: hardware marker requires ci-hardware")
        if "ci-hardware" in groups and len(groups) > 1:
            errors.append(f"{test['name']}: hardware test belongs to a CPU group")
    for group, count in seen.items():
        if not count:
            errors.append(f"{group}: no tests configured")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir")
    args = parser.parse_args()
    result = subprocess.run(
        ["ctest", "--test-dir", args.build_dir, "--show-only=json-v1"],
        check=True,
        capture_output=True,
        text=True,
    )
    tests = json.loads(result.stdout)["tests"]
    errors = validate(tests)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"CTest partition covers {len(tests)} tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
