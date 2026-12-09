#!/usr/bin/env python3
"""The image-decode object must take stream-EOS from gst_helper."""
import subprocess
import sys
from pathlib import Path

NEEDED = ("gst_nvmessage_is_stream_eos", "gst_nvmessage_parse_stream_eos")


def nm_undefined(path: Path) -> set[str]:
    out = subprocess.check_output(["nm", "-u", str(path)], text=True)
    names = set()
    for line in out.splitlines():
        parts = line.split()
        if parts:
            names.add(parts[-1])
    return names


def main() -> int:
    if len(sys.argv) != 6:
        print("usage: link_oracle.py bin obj cxx nvdsgst_meta nvds_meta", file=sys.stderr)
        return 2
    binary = Path(sys.argv[1])
    obj = Path(sys.argv[2])
    cxx = sys.argv[3]
    meta = [sys.argv[4], sys.argv[5]]
    undef = nm_undefined(binary)
    leaked = [s for s in NEEDED if s in undef]
    if leaked:
        print("FAIL stream-EOS still undefined:", " ".join(leaked))
        return 1
    if "cudaGetDevice" not in undef:
        print("FAIL cudaGetDevice was satisfied by a linked stand-in")
        return 1
    defined = subprocess.check_output(["nm", str(binary)], text=True)
    for sym in NEEDED:
        if f" {sym}\n" not in defined and f" {sym}\r\n" not in defined:
            print(f"FAIL {sym} is not defined in the acceptance binary")
            return 1
    neg = subprocess.run(
        [cxx, str(obj), "-o", str(binary.with_name("image_decode_link_negative")),
         "-Wl,--no-undefined", *meta, "-lm"],
        capture_output=True, text=True)
    text = neg.stdout + neg.stderr
    if neg.returncode == 0:
        print("FAIL negative link without gst_helper succeeded")
        return 1
    for sym in NEEDED:
        if sym not in text:
            print(f"FAIL negative link did not mention {sym}")
            print(text[-2000:])
            return 1
    joined = " ".join(sys.argv)
    if "gst_nvmessage_standin" in joined or "cuda_runtime_stub" in joined:
        print("FAIL link line names a stand-in")
        return 1
    print("image_decode_link: ok symbols=gst_nvmessage_is_stream_eos,gst_nvmessage_parse_stream_eos")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
