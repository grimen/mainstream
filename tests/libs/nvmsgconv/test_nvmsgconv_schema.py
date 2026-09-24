# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""DeepStream full message schema (mdsversion 1.0) contract for libnvds_msgconv.

usage: test_nvmsgconv_schema.py <nvmsgconv_schema_dump> <msgconv-config.txt>

Contract sources (Apache-2.0, in-tree; no EULA binaries):
  * src/utils/nvmsgconv/deepstream_schema/eventmsg_payload.cpp -- schema comments
    and key names of generate_event_message (NVDS_PAYLOAD_DEEPSTREAM +
    NvDsEventMsgMeta): messageid / mdsversion / @timestamp / place / sensor /
    analyticsModule / object / event / videoPath.
  * src/utils/nvmsgconv/deepstream_schema/dsmeta_payload.cpp --
    generate_dsmeta_message (msg2p-newapi, NvDsFrameMeta + NvDsObjectMeta).
  * src/utils/nvmsgconv/deepstream_schema/deepstream_schema.cpp -- key-value
    msgconv config ([sensorN] / [placeN] / [analyticsN], enable, a;b;c lists).
  * src/apps/sample_apps/deepstream-test4/dstest4_msgconv_config.txt -- config shape.

The dump driver feeds the inputs; every expected value below is derived from
those inputs + the fixture config (msgconv_schema_config.txt), not from the
implementation's output.
"""

import json
import re
import subprocess
import sys

UUID = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
RFC3339_MS = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$")

FAILS = []


def check(cond, msg):
    if not cond:
        FAILS.append(msg)


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def is_num(v, want):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and abs(v - want) < 1e-6


def expect_obj(parent, key, where):
    v = parent.get(key) if isinstance(parent, dict) else None
    check(isinstance(v, dict), f"{where}: '{key}' must be an object, got {v!r}")
    return v if isinstance(v, dict) else {}


def expect_str(parent, key, want, where):
    v = parent.get(key)
    check(v == want and isinstance(v, str), f"{where}.{key}: want {want!r}, got {v!r}")


def expect_num(parent, key, want, where):
    v = parent.get(key)
    check(is_num(v, want), f"{where}.{key}: want number {want}, got {v!r}")


def expect_int(parent, key, want, where):
    v = parent.get(key)
    check(is_int(v) and v == want, f"{where}.{key}: want int {want}, got {v!r}")


def expect_triple(parent, key, names, values, where):
    o = expect_obj(parent, key, where)
    for n, val in zip(names, values):
        expect_num(o, n, val, f"{where}.{key}")


# Fixture config values (msgconv_schema_config.txt).
SENSOR0 = {
    "id": "CAM_ENTRY_0",
    "type": "Camera",
    "description": "Entrance camera",
    "location": (45.25, -75.5, 48.125),
    "coordinate": (5.5, 10.25, 11.0),
}
PLACE0 = {
    "id": "P0",
    "name": "Endeavor",
    "type": "garage",
    "location": (30.5, -40.25, 100.0),
    "coordinate": (1.0, 2.0, 3.0),
    "sub": ("walsh", "lane1", "P2"),
}
ANALYTICS0 = {"id": "ALPR", "description": "Vehicle Detection", "source": "OpenALR", "version": "2.1"}

# Driver base_event() values.
TS = "2026-04-11T04:59:59.828Z"
# bbox left 10.5 top 20.25 width 30 height 40 -> integer corners.
BBOX = {"topleftx": 10, "toplefty": 20, "bottomrightx": 40, "bottomrighty": 60}


def check_sensor0(root, where):
    s = expect_obj(root, "sensor", where)
    for k in ("id", "type", "description"):
        expect_str(s, k, SENSOR0[k], f"{where}.sensor")
    expect_triple(s, "location", ("lat", "lon", "alt"), SENSOR0["location"], f"{where}.sensor")
    expect_triple(s, "coordinate", ("x", "y", "z"), SENSOR0["coordinate"], f"{where}.sensor")


def check_place0_head(root, where):
    p = expect_obj(root, "place", where)
    for k in ("id", "name", "type"):
        expect_str(p, k, PLACE0[k], f"{where}.place")
    expect_triple(p, "location", ("lat", "lon", "alt"), PLACE0["location"], f"{where}.place")
    return p


def check_place_sub(place, sub_key, names, where):
    sub = expect_obj(place, sub_key, f"{where}.place")
    for n, val in zip(names, PLACE0["sub"]):
        expect_str(sub, n, val, f"{where}.place.{sub_key}")
    expect_triple(sub, "coordinate", ("x", "y", "z"), PLACE0["coordinate"], f"{where}.place.{sub_key}")
    others = {"aisle", "parkingSpot", "entrance", "place-sub-field"} - {sub_key}
    check(not (others & set(place)), f"{where}.place: only '{sub_key}' sub-object expected, got {sorted(place)}")


def check_analytics0(root, where):
    a = expect_obj(root, "analyticsModule", where)
    for k, v in ANALYTICS0.items():
        expect_str(a, k, v, f"{where}.analyticsModule")


def check_root_common(root, where, event_type, ts=TS, video="/data/clip.mp4"):
    mid = root.get("messageid")
    check(isinstance(mid, str) and UUID.match(mid or ""), f"{where}.messageid: uuid, got {mid!r}")
    expect_str(root, "mdsversion", "1.0", where)
    if ts is not None:
        expect_str(root, "@timestamp", ts, where)
    ev = expect_obj(root, "event", where)
    eid = ev.get("id")
    check(isinstance(eid, str) and UUID.match(eid or ""), f"{where}.event.id: uuid, got {eid!r}")
    check(eid != mid, f"{where}: event.id must differ from messageid")
    if event_type is not None:
        expect_str(ev, "type", event_type, f"{where}.event")
    expect_str(root, "videoPath", video, where)
    # flat NvDsEventMsgMeta dump keys are not part of the DS schema
    for flat in ("objClassId", "sensorStr", "trackingId", "frameId", "objType", "ts"):
        check(flat not in root, f"{where}: non-schema root key '{flat}'")


def check_object_common(obj, where, tracking="12345"):
    expect_str(obj, "id", tracking, f"{where}.object")
    for k in ("speed", "direction", "orientation"):
        expect_num(obj, k, 0.0, f"{where}.object")
    b = expect_obj(obj, "bbox", f"{where}.object")
    for k, v in BBOX.items():
        expect_int(b, k, v, f"{where}.object.bbox")


def check_event_object_geo(obj, where):
    expect_triple(obj, "location", ("lat", "lon", "alt"), (1.5, -2.5, 3.25), f"{where}.object")
    expect_triple(obj, "coordinate", ("x", "y", "z"), (4.5, 5.5, 6.5), f"{where}.object")


def t_vehicle_entry(root):
    w = "vehicle_entry"
    check_root_common(root, w, "entry")
    check_sensor0(root, w)
    check_analytics0(root, w)
    # ENTRY + vehicle -> aisle {id, name, level} from place-sub-field1..3
    check_place_sub(check_place0_head(root, w), "aisle", ("id", "name", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    check_event_object_geo(obj, w)
    veh = expect_obj(obj, "vehicle", f"{w}.object")
    for k, v in {"type": "sedan", "make": "Bugatti", "model": "M", "color": "blue",
                 "licenseState": "CA", "license": "XYZ123"}.items():
        expect_str(veh, k, v, f"{w}.object.vehicle")
    expect_num(veh, "confidence", 0.75, f"{w}.object.vehicle")
    sig = obj.get("signature")
    check(isinstance(sig, list) and len(sig) == 2 and is_num(sig[0], 0.125) and is_num(sig[1], 0.5),
          f"{w}.object.signature: want [0.125, 0.5], got {sig!r}")
    check(obj.get("pose") == {}, f"{w}.object.pose: want {{}}, got {obj.get('pose')!r}")
    check("embedding" not in obj, f"{w}.object: no embedding without vector")


def t_person_exit(root):
    w = "person_exit"
    check_root_common(root, w, "exit", video="/tmp/a \"b\"\\\n\tc.mp4")
    # EXIT + non-vehicle -> entrance {name, lane, level}
    check_place_sub(check_place0_head(root, w), "entrance", ("name", "lane", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    per = expect_obj(obj, "person", f"{w}.object")
    for k, v in {"gender": "female", "hair": "black", "cap": "none", "apparel": "formal"}.items():
        expect_str(per, k, v, f"{w}.object.person")
    expect_int(per, "age", 33, f"{w}.object.person")
    expect_num(per, "confidence", 0.75, f"{w}.object.person")
    # pose2D joint names; joints with confidence 0 are omitted; x/y are ints.
    pose = expect_obj(obj, "pose", f"{w}.object")
    check(sorted(pose) == ["nose", "right-shoulder"], f"{w}.object.pose keys: got {sorted(pose)}")
    nose = expect_obj(pose, "nose", f"{w}.object.pose")
    expect_int(nose, "x", 1, f"{w}.object.pose.nose")
    expect_int(nose, "y", 2, f"{w}.object.pose.nose")
    expect_num(nose, "confidence", 0.5, f"{w}.object.pose.nose")
    check("z" not in nose, f"{w}.object.pose.nose: pose2D has no z")
    rs = expect_obj(pose, "right-shoulder", f"{w}.object.pose")
    expect_int(rs, "x", 5, f"{w}.object.pose.right-shoulder")
    expect_int(rs, "y", 6, f"{w}.object.pose.right-shoulder")
    emb = expect_obj(obj, "embedding", f"{w}.object")
    expect_int(emb, "embedding_length", 3, f"{w}.object.embedding")
    vec = emb.get("embedding_vector")
    check(isinstance(vec, list) and len(vec) == 3
          and all(is_num(a, b) for a, b in zip(vec, (0.5, 0.25, -1.0))),
          f"{w}.object.embedding.embedding_vector: got {vec!r}")


def t_face_parked(root):
    w = "face_parked"
    check_root_common(root, w, "parked")
    # PARKED -> parkingSpot {id, type, level}
    check_place_sub(check_place0_head(root, w), "parkingSpot", ("id", "type", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    face = expect_obj(obj, "face", f"{w}.object")
    for k in ("gender", "hair", "cap", "glasses", "facialhair", "name", "eyecolor"):
        expect_str(face, k, "", f"{w}.object.face")
    expect_int(face, "age", 0, f"{w}.object.face")
    expect_num(face, "confidence", 1.0, f"{w}.object.face")


def t_product_moving(root):
    w = "product_moving"
    check_root_common(root, w, "moving")
    check_place_sub(check_place0_head(root, w), "aisle", ("id", "name", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    prod = expect_obj(obj, "product", f"{w}.object")
    for k, v in {"brand": "acme", "type": "box", "shape": "cube"}.items():
        expect_str(prod, k, v, f"{w}.object.product")


def t_vehicle_ext_stopped(root):
    w = "vehicle_ext_stopped"
    check_root_common(root, w, "stopped")
    check_place_sub(check_place0_head(root, w), "aisle", ("id", "name", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    veh = expect_obj(obj, "vehicle", f"{w}.object")
    expect_str(veh, "make", "Volvo", f"{w}.object.vehicle")
    expect_str(veh, "licenseState", "OR", f"{w}.object.vehicle")
    mask = obj.get("maskoutline")
    check(mask == [[1.0, 2.0, 3.0, 4.0], [5.0, 6.0]], f"{w}.object.maskoutline: got {mask!r}")
    sv = expect_obj(obj, "SV3DT", f"{w}.object")
    expect_num(sv, "visibility", 0.5, f"{w}.object.SV3DT")
    check(sv.get("footLocation2D") == [1.5, 2.5], f"{w}.SV3DT.footLocation2D: got {sv.get('footLocation2D')!r}")
    check(sv.get("footLocation3D") == [3.5, 4.5], f"{w}.SV3DT.footLocation3D: got {sv.get('footLocation3D')!r}")
    check(sv.get("convexHull") == [1, 2, 3, 4], f"{w}.SV3DT.convexHull: got {sv.get('convexHull')!r}")


def t_unknown_ids(root):
    w = "unknown_ids"
    check_root_common(root, w, "reset", ts=None, video="")
    check(root.get("@timestamp", "missing") is None, f"{w}: NULL ts -> \"@timestamp\": null")
    # disabled [sensor1] and missing [place9]/[analytics9] -> null members
    for k in ("sensor", "place", "analyticsModule"):
        check(k in root and root[k] is None, f"{w}.{k}: want null, got {root.get(k, 'missing')!r}")
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w)
    # UNKNOWN object type: empty sub-object named by objectId
    check(obj.get("forklift") == {}, f"{w}.object.forklift: want {{}}, got {obj.get('forklift')!r}")


def t_newapi_car(root):
    w = "newapi_car"
    check_root_common(root, w, "", ts=None, video="")
    ts = root.get("@timestamp")
    check(isinstance(ts, str) and RFC3339_MS.match(ts or ""), f"{w}.@timestamp: RFC3339 ms, got {ts!r}")
    check_sensor0(root, w)
    check_analytics0(root, w)
    # msg2p-newapi place: generic place-sub-field {id, name, level}
    check_place_sub(check_place0_head(root, w), "place-sub-field", ("id", "name", "level"), w)
    obj = expect_obj(root, "object", w)
    check_object_common(obj, w, tracking="77")
    car = expect_obj(obj, "car", f"{w}.object")
    expect_num(car, "confidence", 0.75, f"{w}.object.car")
    expect_str(car, "color", "red", f"{w}.object.car")
    check(obj.get("location") == {}, f"{w}.object.location: want {{}}, got {obj.get('location')!r}")
    check(obj.get("coordinate") == {}, f"{w}.object.coordinate: want {{}}, got {obj.get('coordinate')!r}")
    check(root.get("customMessage") == ["hello"], f"{w}.customMessage: got {root.get('customMessage')!r}")


SCENARIOS = {
    "vehicle_entry": t_vehicle_entry,
    "person_exit": t_person_exit,
    "face_parked": t_face_parked,
    "product_moving": t_product_moving,
    "vehicle_ext_stopped": t_vehicle_ext_stopped,
    "unknown_ids": t_unknown_ids,
    "newapi_car": t_newapi_car,
}


def split_payloads(text):
    out, name, buf = {}, None, []
    for line in text.splitlines(keepends=True):
        if line.startswith("=== "):
            if name is not None:
                out[name] = "".join(buf)
            name, buf = line[4:].strip(), []
        else:
            buf.append(line)
    if name is not None:
        out[name] = "".join(buf)
    return out


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    proc = subprocess.run([sys.argv[1], sys.argv[2]], capture_output=True, text=True, timeout=60)
    if proc.returncode != 0:
        FAILS.append(f"driver exit {proc.returncode}: {proc.stderr.strip()}")
    payloads = split_payloads(proc.stdout)
    for name, fn in SCENARIOS.items():
        raw = payloads.get(name)
        if raw is None:
            FAILS.append(f"{name}: no payload")
            continue
        try:
            root = json.loads(raw)
        except ValueError as e:
            FAILS.append(f"{name}: invalid JSON ({e}): {raw[:200]!r}")
            continue
        if not isinstance(root, dict):
            FAILS.append(f"{name}: root must be an object")
            continue
        fn(root)
    for f in FAILS:
        print("FAIL", f)
    if FAILS:
        print(f"{len(FAILS)} FAIL")
        return 1
    print("nvmsgconv schema: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
