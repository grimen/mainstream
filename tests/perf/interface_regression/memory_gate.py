# SPDX-License-Identifier: Apache-2.0
"""Detect sustained growth across complete, warmed lifecycle epochs."""


def assess_profile(profile):
    if not isinstance(profile, dict) or not isinstance(profile.get("samples"), list):
        return dict(status="invalid", reasons=["incomplete_profile"])
    n, epochs, warm = (profile.get(k) for k in ("cycles_per_epoch", "epochs", "warmup_cycles"))
    rows = profile.get("samples", [])
    if (
        type(n) is not int
        or not 1 <= n <= 4096
        or epochs != 10
        or warm != 256
        or len(rows) != epochs + 1
    ):
        return dict(status="invalid", reasons=["incomplete_profile"])
    for i, row in enumerate(rows):
        if not isinstance(row, dict):
            return dict(status="invalid", reasons=["invalid_sample"])
        if (
            type(row.get("cycles")) is not int
            or row["cycles"] != i * n
            or any(type(row.get(k)) is not int or row[k] < 0 for k in ("heap_bytes", "rss_bytes"))
        ):
            return dict(status="invalid", reasons=["invalid_sample"])
    if not any(r["heap_bytes"] for r in rows) or any(r["rss_bytes"] == 0 for r in rows):
        return dict(status="invalid", reasons=["allocator_sampler_unavailable"])
    result = dict(status="pass", reasons=[])
    tail = rows[epochs // 2 :]
    xs = [r["cycles"] for r in tail]
    mx = sum(xs) / len(xs)
    variance = sum((x - mx) ** 2 for x in xs)
    for field, allowance, slope_limit, reason in (
        ("heap_bytes", 65536, 4, "sustained_heap_growth"),
        ("rss_bytes", 1048576, 64, "sustained_resident_growth"),
    ):
        ys = [r[field] for r in tail]
        my = sum(ys) / len(ys)
        covariance = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
        slope = covariance / variance
        total = sum((y - my) ** 2 for y in ys)
        r2 = covariance**2 / (variance * total) if total else 0
        growing_steps = sum(b > a for a, b in zip(ys, ys[1:]))
        result[field] = dict(
            initial=rows[0][field],
            final=rows[-1][field],
            peak=max(r[field] for r in rows),
            late_growth=ys[-1] - ys[0],
            bytes_per_cycle=slope,
            r_squared=r2,
            growth_allowance=allowance,
            slope_limit=slope_limit,
        )
        if ys[-1] - ys[0] > allowance and slope > slope_limit and r2 >= 0.9 and growing_steps >= 2:
            result["reasons"].append(reason)
            result["status"] = "fail"
    return result


def assess_pair(pair):
    if set(pair) != {"reference", "candidate"} or any(not trials for trials in pair.values()):
        return "invalid"
    assessments = [r["assessment"]["status"] for trials in pair.values() for r in trials]
    digests = {r.get("profile", {}).get("check_digest") for trials in pair.values() for r in trials}
    if "invalid" in assessments or len(digests) != 1 or None in digests:
        return "invalid"
    if any(r["assessment"]["status"] == "fail" for r in pair["candidate"]):
        return "fail"
    if any(r["assessment"]["status"] == "fail" for r in pair["reference"]):
        return "invalid"
    return "pass"


def audit_memory_report(directory):
    """Recompute each decision from its hashed raw profile, not copied summary values."""
    import hashlib
    import json
    import statistics
    from pathlib import Path

    directory = Path(directory)
    report = json.loads((directory / "REPORT.json").read_text())
    if not report.get("finished_unix") or report.get("source_verified") is not True:
        raise ValueError("unfinished or unverified memory collection")
    repeats = report.get("controls", {}).get("repetitions", 0)
    if type(repeats) is not int or repeats < 3:
        raise ValueError("insufficient memory repetitions")
    for variant, value in report.get("cpu_evidence", {}).items():
        if variant not in ("reference", "candidate"):
            raise ValueError("unexpected CPU evidence role")
        path = directory.parent / "samples" / (variant + ".json")
        if hashlib.sha256(path.read_bytes()).hexdigest() != value:
            raise ValueError("CPU evidence changed")
    if set(report.get("cpu_evidence", {})) != {"reference", "candidate"}:
        raise ValueError("missing CPU evidence")
    for identity, pair in report["interfaces"].items():
        variants = pair["variants"]
        if set(variants) != {"reference", "candidate"}:
            raise ValueError("incomplete memory pair")
        for trials in variants.values():
            if len(trials) != repeats or {r["trial"] for r in trials} != set(range(repeats)):
                raise ValueError("incomplete memory trials")
            for row in trials:
                name = row.get("log", "")
                if Path(name).name != name or not name:
                    raise ValueError("unsafe memory log")
                log = directory / name
                if hashlib.sha256(log.read_bytes()).hexdigest() != row["log_sha256"]:
                    raise ValueError("memory log digest mismatch")
                if "profile" in row:
                    lines = [
                        s.removeprefix("MEMORY_JSON ")
                        for s in log.read_text().split("\nSTDERR\n", 1)[0].splitlines()
                        if s.startswith("MEMORY_JSON ")
                    ]
                    if len(lines) != 1 or json.loads(lines[0]) != row["profile"]:
                        raise ValueError("memory profile differs from raw log")
                    if row["assessment"] != assess_profile(row["profile"]):
                        raise ValueError("memory decision differs from raw profile")
        if "final_footprints" in pair:
            expected_footprints = {
                v: {
                    field: statistics.median(r["profile"]["samples"][-1][field] for r in trials)
                    for field in ("heap_bytes", "rss_bytes")
                }
                for v, trials in variants.items()
            }
            expected_delta = {
                field: expected_footprints["candidate"][field]
                - expected_footprints["reference"][field]
                for field in ("heap_bytes", "rss_bytes")
            }
            if (
                pair["final_footprints"] != expected_footprints
                or pair.get("candidate_minus_reference") != expected_delta
            ):
                raise ValueError("memory footprint summary differs from raw profiles")
        if pair["status"] != assess_pair(variants):
            raise ValueError(identity + ": memory pair status mismatch")
    statuses = [row["status"] for row in report["interfaces"].values()]
    expected = (
        "fail"
        if "fail" in statuses
        else "incomplete"
        if report.get("unmeasured") or "invalid" in statuses
        else "pass"
    )
    if report["status"] != expected:
        raise ValueError("memory collection status mismatch")
    return report
