"""Independent oracle for the public Triton ensemble's batch count contract."""

import math
from collections import Counter, defaultdict


def validate_capture(
    capture, score_tolerance=0.0, expected_stream_ids=(0, 1, 2, 3), min_distinct_counts=2
):
    if type(score_tolerance) not in (int, float) or score_tolerance != 0:
        raise ValueError("classifier threshold must be strict >0.51 without tolerance")
    expected = set(expected_stream_ids)
    if (
        not expected
        or len(expected) != len(expected_stream_ids)
        or any(type(stream_id) is not int or stream_id < 0 for stream_id in expected)
    ):
        raise ValueError("invalid configured stream IDs")
    if type(min_distinct_counts) is not int or min_distinct_counts < 2:
        raise ValueError("invalid per-stream count minimum")
    if capture.get("origin") != "deepstream-app:TritonBackendEnsemble":
        raise ValueError("trace must come from the named unmodified app path")
    if capture.get("eos") is not True:
        raise ValueError("app did not reach EOS")
    batches = capture.get("batches")
    if not isinstance(batches, list) or not batches:
        raise ValueError("no ensemble output batches")

    totals = defaultdict(int)
    observed = defaultdict(set)
    for batch in batches:
        requests = batch.get("requests") if isinstance(batch, dict) else None
        if not isinstance(requests, list) or not requests:
            raise ValueError("empty or malformed ensemble batch")
        stream_ids = []
        for request in requests:
            if not isinstance(request, dict):
                raise ValueError("malformed ensemble result")
            stream_id = request.get("stream_id")
            if type(stream_id) is not int or stream_id < 0:
                raise ValueError("invalid stream ID")
            for field in ("vehicle_make", "vehicle_type"):
                if not isinstance(request.get(field), str) or not request[field].strip():
                    raise ValueError(f"missing {field} classification label")
            for field in ("vehicle_make_score", "vehicle_type_score"):
                score = request.get(field)
                if not isinstance(score, (int, float)) or not math.isfinite(score):
                    raise ValueError(f"missing finite {field}")
                if not 0.51 < score <= 1.0:
                    raise ValueError(f"unqualified {field}")
            stream_ids.append(stream_id)
        occurrences = Counter(stream_ids)
        for stream_id, count in occurrences.items():
            totals[stream_id] += count
        for request in requests:
            stream_id = request["stream_id"]
            value = request.get("count")
            if type(value) is not int or value != totals[stream_id]:
                raise ValueError(f"incorrect independent count for stream {stream_id}")
            observed[stream_id].add(value)

    if set(observed) != expected:
        raise ValueError("trace does not cover exactly the configured stream IDs")
    if any(len(observed[stream_id]) < min_distinct_counts for stream_id in expected):
        raise ValueError("each configured stream must show advancing counts")
