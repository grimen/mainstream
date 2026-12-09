#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Audit resource observations without treating finite ranges as a proven bound."""

import argparse
import json
import re
import statistics
from pathlib import Path

from direct_metrics import CELLS
from environment import sha256
from run_e2e import observe_resources, validate_csv, validate_result

BUFFER_GROUPS = {"total", "source", "mux", "infer", "sink"}
COPY_FIELDS = {
    "sync_calls",
    "async_calls",
    "h2h_bytes",
    "h2d_bytes",
    "d2h_bytes",
    "d2d_bytes",
    "default_bytes",
    "unknown_bytes",
}
POOL_FIELDS = {
    "calls",
    "success",
    "empty_misses",
    "dontwait",
    "flushing",
    "other",
    "elapsed_ns",
    "max_elapsed_ns",
}
CREATION_FIELDS = {
    "success",
    "slots",
    "mux_success",
    "mux_slots",
    "other_success",
    "other_slots",
    "unknown_success",
    "unknown_slots",
    "null_outputs",
}
HEAP_FIELDS = {"arena_bytes", "in_use_bytes", "free_bytes", "mmap_bytes"}
API_ERRORS = {"overflows", "untracked_releases", "binding_overflows", "resolution_failures"}
DRM_MEMORY_PREFIXES = (
    "drm-memory-",
    "drm-total-",
    "drm-resident-",
    "drm-shared-",
    "drm-purgeable-",
)


def unsigned(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def ranges(values):
    """Keep endpoint medians and ranges; the caller must assess growth separately."""
    width = max(1, len(values) // 5)
    first, last = statistics.median(values[:width]), statistics.median(values[-width:])
    return {
        "min": min(values),
        "max": max(values),
        "first": values[0],
        "last": values[-1],
        "first_quintile_median": first,
        "last_quintile_median": last,
        "quintile_median_change": last - first,
    }


def audit_drm_samples(rows, window):
    """Summarize AMDGPU fdinfo by PCI device; never add alias FDs twice."""
    failures, observations = set(), []
    units = {"B": 1, "KiB": 1024, "MiB": 1024**2, "GiB": 1024**3}
    start, end = window["measurement_started_us"], window["measurement_ended_us"]
    for row in rows:
        if not row.get("alive") or not start <= row.get("monotonic_us", -1) < end:
            continue
        values, seen, device_fields = {}, {}, {}
        clients = row.get("drm_clients", [])
        if not isinstance(clients, list):
            failures.add("invalid_drm_clients")
            clients = []
        for client in clients:
            if not isinstance(client, dict):
                failures.add("invalid_drm_client")
                continue
            if client.get("drm-driver") != "amdgpu":
                continue
            device, identity = client.get("drm-pdev"), client.get("drm-client-id")
            if not device or not identity:
                failures.add("missing_drm_client_identity")
                continue
            key = (device, identity)
            if key in seen:
                if seen[key] != client:
                    failures.add("conflicting_drm_alias")
                continue
            seen[key] = client
            names = {name for name in client if name.startswith(DRM_MEMORY_PREFIXES)}
            if device in device_fields and names != device_fields[device]:
                failures.add("inconsistent_drm_fields")
            device_fields[device] = names
            for name, value in client.items():
                if not name.startswith(DRM_MEMORY_PREFIXES):
                    continue
                match = re.fullmatch(r"(\d+)\s+(B|KiB|MiB|GiB)", str(value))
                if value == "0":
                    size = 0
                elif match:
                    size = int(match[1]) * units[match[2]]
                else:
                    failures.add("unknown_drm_memory_units")
                    continue
                field = device + "." + name
                values[field] = values.get(field, 0) + size
        observations.append(values)
    keys = set().union(*(set(values) for values in observations))
    complete = bool(keys) and not failures and all(set(values) == keys for values in observations)
    return {
        "scope": "AMDGPU fdinfo bytes by PCI device; unique clients",
        "coverage": "observed" if complete else "partial" if keys else "unmeasured",
        "steady_samples": len(observations),
        "failures": sorted(failures),
        "metrics": {
            key: ranges([values[key] for values in observations if key in values])
            for key in sorted(keys)
        },
    }


def audit_counter_samples(rows, kind, pid, window, seconds):
    failures = set()
    coverage = {
        "surface_objects": "unmeasured",
        "surface_creations": "unmeasured",
        "pool_origins": "unmeasured",
        "buffer_pid": "execution_stdout",
    }
    result = {
        "valid": False,
        "failures": [],
        "steady_samples": 0,
        "bounds_verdict": "unassessed",
        "coverage": coverage,
        "metrics": {},
    }
    if kind not in {"api", "buffers"}:
        raise ValueError("counter kind must be api or buffers")
    if not isinstance(rows, list) or not rows or any(not isinstance(row, dict) for row in rows):
        result["failures"] = ["missing_or_invalid_samples"]
        return result
    start, end = window.get("measurement_started_us"), window.get("measurement_ended_us")
    if not unsigned(start) or not unsigned(end) or end <= start:
        result["failures"] = ["invalid_measurement_window"]
        return result
    ticks = [row.get("monotonic_us") for row in rows]
    clocks_valid = all(unsigned(tick) and tick > 0 for tick in ticks)
    if not clocks_valid or any(b <= a for a, b in zip(ticks, ticks[1:])):
        failures.add("counter_clock_order")
    steady = [
        row
        for row in rows
        if unsigned(row.get("monotonic_us")) and start <= row["monotonic_us"] < end
    ]
    result["steady_samples"] = len(steady)
    if (
        len(steady) < max(1, seconds - 2)
        or not steady
        or steady[0]["monotonic_us"] - start > 1_500_000
        or end - steady[-1]["monotonic_us"] > 1_500_000
        or any(
            b["monotonic_us"] - a["monotonic_us"] > 2_500_000 for a, b in zip(steady, steady[1:])
        )
    ):
        failures.add("counter_clock_coverage")
    if rows[-1].get("final") is not True or not unsigned(ticks[-1]) or ticks[-1] < end:
        failures.add("missing_final_sample")
    if any(row.get("final") is not False for row in rows[:-1]):
        failures.add("premature_final_sample")

    previous = {}
    flattened = []
    expected_groups = (
        set(rows[0].get("counts", {})) if isinstance(rows[0].get("counts"), dict) else set()
    )
    if not expected_groups or (kind == "buffers" and expected_groups != BUFFER_GROUPS):
        failures.add("counter_groups")

    def fields(mapping, names, prefix, values, cumulative=False):
        if not isinstance(mapping, dict) or not names <= mapping.keys():
            failures.add("missing_counter_fields")
            return False
        valid = True
        for name in names:
            value, key = mapping.get(name), prefix + name
            if not unsigned(value):
                failures.add("invalid_counter_value")
                valid = False
                continue
            values[key] = value
            if cumulative:
                if key in previous and value < previous[key]:
                    failures.add("counter_reversal")
                previous[key] = value
        return valid

    for row in rows:
        values = {}
        counts = row.get("counts")
        if not isinstance(counts, dict) or set(counts) != expected_groups:
            failures.add("counter_groups")
            counts = {}
        for group, count in counts.items():
            if not fields(count, {"created", "released", "live"}, group + ".", values):
                continue
            fields(count, {"created", "released"}, group + ".", values, True)
            if count["created"] - count["released"] != count["live"]:
                failures.add("lifetime_conservation")
            if kind == "api":
                if (
                    fields(count, {"units"}, group + ".", values)
                    and not count["live"]
                    and count["units"]
                ):
                    failures.add("units_without_live_ownership")
            elif fields(
                count,
                {"peak", "observations", "pooled_observations", "private_observations"},
                group + ".",
                values,
                True,
            ):
                if count["peak"] < count["live"]:
                    failures.add("peak_below_live")
                if (
                    count["pooled_observations"] + count["private_observations"]
                    != count["observations"]
                ):
                    failures.add("pool_membership_conservation")
            if row is rows[-1] and (
                count["live"]
                or count["created"] != count["released"]
                or (kind == "api" and count.get("units"))
            ):
                failures.add("unretired_ownership")
        if kind == "buffers":
            if row.get("errors") != 0:
                failures.add("buffer_observation_errors")
        else:
            if not unsigned(pid) or pid <= 0 or row.get("pid") != pid:
                failures.add("api_pid")
            if any(row.get(field) != 0 for field in API_ERRORS):
                failures.add("api_observation_errors")
            if not isinstance(row.get("surface_observation"), bool) or row.get(
                "surface_observation"
            ) is not rows[0].get("surface_observation"):
                failures.add("surface_scope")
            if row.get("surface_observation") is True:
                coverage["surface_objects"] = "observed"
            if row.get("gst_pool_observation") is not True:
                failures.add("pool_scope")
            fields(row.get("copies"), COPY_FIELDS, "copies.", values, True)
            fields(row.get("glibc_heap"), HEAP_FIELDS, "glibc_heap.", values)
            pool = row.get("gst_pool")
            if fields(pool, POOL_FIELDS, "gst_pool.", values, True):
                if (
                    pool["calls"]
                    != sum(pool[name] for name in ("success", "empty_misses", "flushing", "other"))
                    or not 0 <= pool["empty_misses"] <= pool["dontwait"] <= pool["calls"]
                ):
                    failures.add("pool_outcome_conservation")
            for flag in ("surface_creation_observation", "gst_pool_origin_observation"):
                declared = row.get(flag, False)
                if not isinstance(declared, bool) or declared is not rows[0].get(flag, False):
                    failures.add("inconsistent_origin_scope")
            if row.get("surface_creation_observation") is True:
                creation = row.get("surface_creations")
                surfaces = counts.get("surfaces")
                if (
                    row.get("surface_observation") is not False
                    or not isinstance(surfaces, dict)
                    or any(
                        surfaces.get(field, 0) for field in ("created", "released", "live", "units")
                    )
                ):
                    failures.add("creation_only_scope")
                if fields(creation, CREATION_FIELDS, "surface_creations.", values, True):
                    if creation["null_outputs"] or any(
                        creation[field]
                        != sum(
                            creation[origin + "_" + field] for origin in ("mux", "other", "unknown")
                        )
                        for field in ("success", "slots")
                    ):
                        failures.add("surface_creation_conservation")
                    coverage["surface_creations"] = (
                        "partial" if creation["unknown_success"] else "observed"
                    )
            if row.get("gst_pool_origin_observation") is True:
                origins = [row.get("gst_pool_" + name) for name in ("mux", "other", "unknown")]
                valid_origins = [
                    fields(origin, POOL_FIELDS, "gst_pool_" + name + ".", values, True)
                    for name, origin in zip(("mux", "other", "unknown"), origins)
                ]
                if all(valid_origins) and isinstance(pool, dict) and POOL_FIELDS <= pool.keys():
                    if any(
                        pool[field] != sum(origin[field] for origin in origins)
                        for field in POOL_FIELDS - {"max_elapsed_ns"}
                    ) or pool["max_elapsed_ns"] != max(
                        origin["max_elapsed_ns"] for origin in origins
                    ):
                        failures.add("pool_origin_conservation")
                    for origin in origins:
                        if (
                            origin["calls"]
                            != sum(
                                origin[field]
                                for field in ("success", "empty_misses", "flushing", "other")
                            )
                            or not 0
                            <= origin["empty_misses"]
                            <= origin["dontwait"]
                            <= origin["calls"]
                        ):
                            failures.add("pool_origin_outcomes")
                    coverage["pool_origins"] = "partial" if origins[-1]["calls"] else "observed"
        flattened.append((row, values))
    steady_values = [
        values
        for row, values in flattened
        if unsigned(row.get("monotonic_us")) and start <= row["monotonic_us"] < end
    ]
    keys = set.intersection(*(set(values) for values in steady_values)) if steady_values else set()
    result["metrics"] = {
        key: ranges([values[key] for values in steady_values]) for key in sorted(keys)
    }
    result["failures"] = sorted(failures)
    result["valid"] = not failures
    return result


def json_lines(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


def digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def audit_entry(root, entry, controls, seconds=None):
    """Resolve files beneath the supplied root, never the recorded remote path."""
    proof = {"valid": False, "failures": [], "bounds_verdict": "unassessed"}
    failures = []
    if not isinstance(entry, dict):
        return proof | {"failures": ["invalid_entry"]}
    cell, tag, mode = (entry.get(key) for key in ("cell", "tag", "mode"))
    if (
        cell not in CELLS
        or not isinstance(tag, str)
        or re.fullmatch(r"[a-zA-Z0-9_-]+", tag) is None
        or mode not in {"normal", "buffers", "both"}
    ):
        return proof | {"failures": ["invalid_entry_identity"]}
    proof.update(cell=cell, tag=tag, mode=mode)
    directory = Path(root) / "amd" / cell
    log = directory / (tag + ".log")
    try:
        execution = json.loads(log.with_suffix(".execution.json").read_text())
        if not isinstance(execution, dict) or execution != entry.get("execution"):
            failures.append("execution_content")
        pid = execution.get("pid")
        if (
            not unsigned(pid)
            or pid <= 0
            or execution.get("returncode") != 0
            or execution.get("timeout") is not False
            or execution.get("artifacts_unchanged") is not True
        ):
            failures.append("execution_failed")
        artifacts = execution.get("artifacts_sha256")
        if (
            not isinstance(artifacts, dict)
            or not artifacts
            or any(not digest(value) for value in artifacts.values())
        ):
            failures.append("artifact_provenance")
        expected = {
            tag + suffix
            for suffix in (
                ".log",
                ".csv",
                ".execution.json",
                ".resources.jsonl",
                ".telemetry.jsonl",
            )
        }
        if mode == "both":
            expected.add(f"{tag}.api.{pid}.jsonl")
        files = entry.get("files_sha256", {})
        if not isinstance(files, dict) or set(files) != expected:
            failures.append("file_set")
        for name in expected:
            recorded = files.get(name) if isinstance(files, dict) else None
            if not digest(recorded) or sha256(directory / name) != recorded:
                failures.append("file_digest:" + name)
        recorded_files = execution.get("files_sha256", {})
        if not isinstance(recorded_files, dict):
            recorded_files = {}
        for suffix in (".log", ".resources.jsonl", ".telemetry.jsonl"):
            path = log.with_suffix(suffix)
            candidates = [
                value for name, value in recorded_files.items() if Path(name).name == path.name
            ]
            if len(candidates) != 1 or not digest(candidates[0]) or sha256(path) != candidates[0]:
                failures.append("execution_file_digest:" + path.name)
        helpers = entry.get("helper_api_files", {})
        if not isinstance(helpers, dict):
            failures.append("helper_file_set")
        else:
            for name, value in helpers.items():
                if (
                    Path(name).name != name
                    or not name.startswith(tag + ".api.")
                    or not digest(value)
                    or sha256(directory / name) != value
                ):
                    failures.append("helper_file_digest")
        text = log.read_text(errors="replace")
        results = [json.loads(line[7:]) for line in text.splitlines() if line.startswith("RESULT ")]
        result = results[0] if len(results) == 1 and isinstance(results[0], dict) else {}
        if result != entry.get("result"):
            failures.append("result_content")
        seconds = seconds if seconds is not None else result.get("measured_seconds")
        if not unsigned(seconds) or seconds < 1:
            return proof | {"failures": sorted(set(failures + ["measurement_duration"]))}
        sources = int(cell.split("_")[0][1:])
        failures.extend(validate_result(result, sources, seconds, 0))
        failures.extend(validate_csv(log.with_suffix(".csv"), result, 0))
        if (
            not isinstance(execution.get("wall_seconds"), (int, float))
            or execution["wall_seconds"] < seconds
        ):
            failures.append("execution_window")
        resources = json_lines(log.with_suffix(".resources.jsonl"))
        if any(sample.get("pid") != pid for sample in resources):
            failures.append("resource_pid")
        summary = observe_resources(resources, result)
        if not summary["coverage_complete"]:
            failures.append("resource_clock_coverage")
        proof["process_resources"] = summary
        proof["drm_memory"] = audit_drm_samples(resources, result)
        if proof["drm_memory"]["failures"]:
            failures.append("drm_memory_invalid")
        graphs = [
            dict((key, int(value)) for key, value in re.findall(r"([a-z]+)=(\d+)", line))
            for line in text.splitlines()
            if "mainstream-migraphx-graph:" in line
        ]
        if controls.get("MAINSTREAM_MIGRAPHX_GRAPH") == "1" and (
            not graphs
            or any(
                c.get("captures") != 1
                or c.get("replays", 0) <= 0
                or c.get("fallbacks") != 0
                or c.get("disabled") != 0
                for c in graphs
            )
        ):
            failures.append("graph_replay")
        if mode != "normal":
            buffers = [
                json.loads(line[13:])
                for line in text.splitlines()
                if line.startswith("BUFFER_STATS ")
            ]
            proof["buffers"] = audit_counter_samples(buffers, "buffers", pid, result, seconds)
            if not proof["buffers"]["valid"]:
                failures.append("buffer_counters")
            if not buffers or any(
                buffers[-1].get("counts", {}).get(name, {}).get("observations", 0) <= 0
                for name in BUFFER_GROUPS
            ):
                failures.append("buffer_stage_coverage")
        if mode == "both":
            api = json_lines(directory / f"{tag}.api.{pid}.jsonl")
            proof["api"] = audit_counter_samples(api, "api", pid, result, seconds)
            if not proof["api"]["valid"]:
                failures.append("api_counters")
            final = api[-1] if api else {}
            counts = final.get("counts", {})
            positive = {
                "hip_device",
                "hip_host",
                "hip_events",
                "hip_streams",
                "hip_graphs",
                "hip_execs",
                "hip_external",
                "hip_mappings",
                "va_surfaces",
                "va_contexts",
                "va_configs",
                "va_buffers",
            }
            if set(counts) != positive | {"surfaces", "hip_registered_host"} or any(
                counts.get(name, {}).get("created", 0) <= 0 for name in positive
            ):
                failures.append("api_group_coverage")
            if final.get("gst_pool", {}).get("success", 0) <= 0 or any(
                final.get("copies", {}).get(name, 0) <= 0 for name in ("async_calls", "d2h_bytes")
            ):
                failures.append("api_pool_or_copy_coverage")
        proof["result"] = result
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError):
        failures.append("missing_or_invalid_raw_evidence")
    proof["failures"] = sorted(set(failures))
    proof["valid"] = not failures
    return proof


def audit_series(root):
    root = Path(root)
    path = root / "diagnostic.json"
    output = {
        "valid": False,
        "bounds_verdict": "unassessed",
        "manifest_sha256": sha256(path),
        "failures": [],
        "runs": [],
    }
    try:
        record = json.loads(path.read_text())
        entries = record["runs"]
        if not isinstance(entries, list) or not isinstance(record.get("controls"), dict):
            raise ValueError("invalid series")
        plan = {(cell, "compatibility"): ("both", 5) for cell in CELLS}
        plan.update(
            {
                (cell, f"overhead-{mode}-{index}"): (mode, 30)
                for cell in (CELLS[0], CELLS[2])
                for mode in ("normal", "buffers", "both")
                for index in range(1, 4)
            }
        )
        plan.update({(cell, "sustained-resources"): ("both", 300) for cell in CELLS})
        plan.update({(cell, "short-loop"): ("both", 30) for cell in (CELLS[0], CELLS[3], CELLS[4])})
        identities = [(entry.get("cell"), entry.get("tag")) for entry in entries]
        if (
            len(identities) != len(plan)
            or set(identities) != set(plan)
            or not record.get("finished_utc")
        ):
            output["failures"].append("incomplete_or_duplicate_protocol")
        for entry in entries:
            protocol = plan.get((entry.get("cell"), entry.get("tag")))
            proof = audit_entry(root, entry, record["controls"], protocol[1] if protocol else None)
            if not protocol or entry.get("mode") != protocol[0]:
                proof["failures"].append("unexpected_protocol")
                proof["valid"] = False
            if entry.get("tag") == "short-loop":
                frames = int(record["short_clip"]["probe"]["streams"][0]["nb_frames"])
                lengths = [
                    rate * 30 / frames for rate in proof.get("result", {}).get("source_rates", [])
                ]
                proof["measured_clip_lengths_per_source"] = lengths
                if not lengths or any(value < 3 for value in lengths):
                    proof["failures"].append("insufficient_short_clip_restarts")
                    proof["valid"] = False
            output["runs"].append(proof)
        if any(not entry["valid"] for entry in output["runs"]):
            output["failures"].append("invalid_raw_runs")
        output["overhead_fps"] = {}
        for cell in (CELLS[0], CELLS[2]):
            output["overhead_fps"][cell] = {}
            for mode in ("normal", "buffers", "both"):
                values = [
                    run["result"]["pipeline_fps"]
                    for run in output["runs"]
                    if run["valid"]
                    and run["cell"] == cell
                    and run["mode"] == mode
                    and run["tag"].startswith("overhead-")
                ]
                output["overhead_fps"][cell][mode] = (
                    statistics.median(values) if len(values) == 3 else None
                )
    except (
        OSError,
        ValueError,
        TypeError,
        KeyError,
        AttributeError,
        IndexError,
        ZeroDivisionError,
    ):
        output["failures"].append("missing_or_invalid_series")
    output["valid"] = not output["failures"]
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    proof = audit_series(args.root)
    args.output.write_text(json.dumps(proof, indent=2) + "\n")
    print(json.dumps({key: value for key, value in proof.items() if key != "runs"}, indent=2))
    raise SystemExit(0 if proof["valid"] else 1)


if __name__ == "__main__":
    main()
