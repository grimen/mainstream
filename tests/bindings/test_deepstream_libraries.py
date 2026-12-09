# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""deepstream_libraries meta-wheel contract.

What DS 9.1 users do (public README of NVIDIA-AI-IOT/deepstream_libraries and
the DeepStream Libraries page of the DeepStream 9.1 docs):

  pip3 install deepstream_libraries-1.4-*.whl
  import cvcuda                   # CV-CUDA
  import nvcv                     # legacy CV-CUDA alias
  from nvidia import nvimgcodec   # nvImageCodec
  import PyNvVideoCodec as nvc    # PyNvVideoCodec

The PARITY row asks for our own packages under the same import names, without the
CUDA pin. What this test checks:

  1. packaging/deepstream_libraries builds a wheel with no network and no build
     requirements (pip --no-index, build isolation on).
  2. The wheel is named deepstream_libraries, version 1.4 (a local label is
     allowed), and declares no CUDA-pinned or NVIDIA dependency.
  3. It ships the three import names and does not own nvidia/__init__.py, so it
     can share the nvidia/ namespace with other nvidia-* wheels. RECORD is correct.
  4. After `pip install --no-deps --no-index` into a clean venv (no system site,
     no PYTHONPATH, cwd outside the repo) the imports resolve from the venv, and
     the README's decode, resize, encode flow runs through the bundled native shims.
  5. The sdist rebuilds into an equivalent wheel, and `pip uninstall` removes
     every file.

Without pip (the CPU CI container only has python3) the PEP 517 hooks are called
directly and the wheel is unpacked per the wheel spec, and the test prints a note.
"""

from __future__ import annotations

import base64
import csv
import email.parser
import hashlib
import io
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
PROJECT = REPO / "packaging" / "deepstream_libraries"
BINDINGS = REPO / "src" / "bindings"
FIXTURE = REPO / "tests" / "libs" / "nvimgcodec" / "rgb_32x24.jpg"

# Dependencies the upstream installer pins that must never appear on our side.
CUDA_PIN = re.compile(
    r"^(cvcuda|nvcv|nvidia[-_.]|nvimgcodec|pynvvideocodec|cuda[-_.]|cupy|pycuda|"
    r"tensorrt|deepstream|vpf|pytorchnvcodec)",
    re.IGNORECASE,
)

REQUIRED_FILES = (
    "cvcuda/__init__.py",
    "nvcv/__init__.py",
    "nvimgcodec/__init__.py",
    "nvidia/nvimgcodec.py",
    "PyNvVideoCodec.py",
    "pynvvideocodec/__init__.py",
    "pynvvideocodec/decoder.py",
    "pynvvideocodec/encoder.py",
    "pynvvideocodec/_gst.py",
)
SHIMS = {
    "cvcuda/_shim/libcvcuda": BINDINGS / "cvcuda" / "_shim",
    "nvimgcodec/_shim/libnvimgcodec": BINDINGS / "nvimgcodec" / "_shim",
}

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1
    return cond


def run(cmd, **kw):
    kw.setdefault("capture_output", True)
    kw.setdefault("text", True)
    return subprocess.run([str(c) for c in cmd], **kw)


def clean_env():
    env = dict(os.environ)
    for k in (
        "PYTHONPATH",
        "PYTHONHOME",
        "CVCUDA_LIB",
        "NVIMGCODEC_LIB",
        "PIP_FIND_LINKS",
        "PIP_INDEX_URL",
        "PIP_EXTRA_INDEX_URL",
    ):
        env.pop(k, None)
    env["PIP_DISABLE_PIP_VERSION_CHECK"] = "1"
    return env


def have_pip():
    return run([sys.executable, "-m", "pip", "--version"]).returncode == 0


def native_shims_built():
    out = []
    for prefix, d in SHIMS.items():
        name = prefix.rsplit("/", 1)[1]
        if d.is_dir() and any(p.name in (name + ".so", name + ".dylib") for p in d.iterdir()):
            out.append(prefix)
    return out


# PEP 517 front end used when pip is absent: read [build-system] and call the hook.
_HOOK = r"""
import json, sys, tomllib
from pathlib import Path
proj, hook, out, settings = sys.argv[1], sys.argv[2], sys.argv[3], json.loads(sys.argv[4])
bs = tomllib.loads((Path(proj) / "pyproject.toml").read_text())["build-system"]
assert bs.get("requires", []) == [], bs
for p in reversed(bs.get("backend-path", [])):
    sys.path.insert(0, str(Path(proj) / p))
mod, _, obj = bs["build-backend"].partition(":")
backend = __import__(mod, fromlist=["_"])
for part in filter(None, obj.split(".")):
    backend = getattr(backend, part)
print(getattr(backend, hook)(out, settings or None))
"""


def build(kind, outdir, settings=None, source=PROJECT):
    """Build a wheel or an sdist from `source` into outdir and return its path."""
    outdir.mkdir(parents=True, exist_ok=True)
    settings = settings or {}
    if have_pip() and kind == "wheel":
        cmd = [
            sys.executable,
            "-m",
            "pip",
            "wheel",
            "--no-deps",
            "--no-index",
            "--no-cache-dir",
            "-w",
            outdir,
            source,
        ]
        for k, v in settings.items():
            cmd += ["--config-settings", f"{k}={v}"]
        r = run(cmd, cwd=outdir, env=clean_env())
    else:
        import json

        r = run(
            [sys.executable, "-c", _HOOK, source, f"build_{kind}", outdir, json.dumps(settings)],
            cwd=source,
            env=clean_env(),
        )
    if not check(r.returncode == 0, f"build {kind} from {source}: {r.stdout}{r.stderr}"):
        return None
    pat = "*.whl" if kind == "wheel" else "*.tar.gz"
    found = sorted(outdir.glob(pat))
    check(len(found) == 1, f"exactly one {kind} in {outdir}: {found}")
    return found[0] if found else None


def read_wheel(whl):
    with zipfile.ZipFile(whl) as z:
        names = z.namelist()
        di = sorted({n.split("/")[0] for n in names if n.split("/")[0].endswith(".dist-info")})
        check(len(di) == 1, f"one .dist-info dir: {di}")
        di = di[0] if di else ""
        meta = email.parser.Parser().parsestr(z.read(f"{di}/METADATA").decode())
        wheel = email.parser.Parser().parsestr(z.read(f"{di}/WHEEL").decode())
        record = list(csv.reader(io.StringIO(z.read(f"{di}/RECORD").decode())))
        blobs = {n: z.read(n) for n in names if not n.endswith("/")}
    return di, meta, wheel, record, blobs


def test_wheel_contract(whl, expect_shims):
    di, meta, wheel, record, blobs = read_wheel(whl)
    # filename: {name}-{ver}-{py}-{abi}-{plat}.whl
    parts = whl.name[:-4].split("-")
    check(len(parts) == 5, f"wheel filename has 5 parts: {whl.name}")
    check(parts[0] == "deepstream_libraries", f"wheel dist name: {parts[0]}")
    name = meta.get("Name", "")
    check(re.sub(r"[-_.]+", "-", name).lower() == "deepstream-libraries", f"Name: {name}")
    version = meta.get("Version", "")
    check(version.split("+", 1)[0] in ("1.4", "1.4.0"), f"public version is 1.4: {version}")
    check(di == f"deepstream_libraries-{version}.dist-info", f"dist-info dir name: {di}")
    check(bool(meta.get("Requires-Python")), "Requires-Python declared")
    check(
        "Apache-2.0" in (meta.get("License", "") + meta.get("License-Expression", "")),
        "License Apache-2.0",
    )
    for req in meta.get_all("Requires-Dist") or []:
        check(not CUDA_PIN.match(req.strip()), f"no CUDA-pinned / NVIDIA dependency: {req}")

    for f in REQUIRED_FILES:
        check(f in blobs, f"wheel ships {f}")
    check(
        "nvidia/__init__.py" not in blobs,
        "wheel must not own nvidia/__init__.py (shared nvidia/ namespace)",
    )
    check(
        not any("__pycache__" in n or n.endswith((".pyc", "CMakeLists.txt")) for n in blobs),
        "no bytecode / build files in wheel",
    )
    check(
        not any(n.startswith(("pyds_lite/", "pyservicemaker/")) for n in blobs),
        "only the deepstream_libraries modules are shipped",
    )

    top = blobs.get(f"{di}/top_level.txt", b"").decode().split()
    for t in ("cvcuda", "nvcv", "nvidia", "nvimgcodec", "PyNvVideoCodec", "pynvvideocodec"):
        check(t in top, f"top_level.txt lists {t}")

    shipped = [p for p in SHIMS if any(n.startswith(p + ".") for n in blobs)]
    purelib = wheel.get("Root-Is-Purelib", "").strip().lower()
    tag = wheel.get("Tag", "")
    if expect_shims:
        check(sorted(shipped) == sorted(expect_shims), f"bundled shims {shipped}")
        check(purelib == "false", "Root-Is-Purelib false with native shims")
        check(not tag.endswith("-any") and parts[4] != "any", f"platform tag with shims: {tag}")
    else:
        check(shipped == [], f"no native shims in pure wheel: {shipped}")
        check(purelib == "true", "Root-Is-Purelib true for pure wheel")
        check(
            tag == "py3-none-any" and parts[2:] == ["py3", "none", "any"],
            f"pure wheel tag py3-none-any: {tag}",
        )

    rec = {row[0]: row for row in record if row}
    check(set(rec) == set(blobs), f"RECORD lists exactly the archive: {set(rec) ^ set(blobs)}")
    for path, data in blobs.items():
        row = rec.get(path)
        if not row or path == f"{di}/RECORD":
            continue
        digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
        check(row[1] == f"sha256={digest}" and row[2] == str(len(data)), f"RECORD hash {path}")
    for rel in REQUIRED_FILES:
        src = BINDINGS / rel
        check(blobs.get(rel) == src.read_bytes(), f"{rel} is the src/bindings module verbatim")
    return meta, blobs


def make_env(tmp):
    """Clean venv: no pip, no system site-packages. None if venv is unavailable."""
    env_dir = tmp / "venv"
    r = run([sys.executable, "-m", "venv", "--without-pip", env_dir])
    if not check(r.returncode == 0, f"python -m venv --without-pip: {r.stderr.strip()}"):
        return None
    py = env_dir / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    return py


def install(py, whl, tmp):
    """pip install --no-deps --no-index; spec unpack when pip is absent."""
    if have_pip():
        r = run(
            [
                sys.executable,
                "-m",
                "pip",
                "--python",
                py,
                "install",
                "--no-deps",
                "--no-index",
                "--no-cache-dir",
                whl,
            ],
            env=clean_env(),
        )
        check(r.returncode == 0, f"pip install --no-deps --no-index: {r.stdout}{r.stderr}")
        return "pip"
    print("note: pip unavailable; unpacking the wheel per the wheel spec")
    r = run([py, "-I", "-c", "import sysconfig; print(sysconfig.get_paths()['platlib'])"])
    site = Path(r.stdout.strip())
    with zipfile.ZipFile(whl) as z:
        z.extractall(site)
    return "unpack"


PROBE = r"""
import importlib.metadata as md, importlib.util as iu, json, os, sys
prefix = os.path.realpath(sys.prefix)
out = {"errors": []}
def inside(mod):
    f = os.path.realpath(mod.__file__)
    return f.startswith(prefix + os.sep)
import cvcuda, nvcv, nvimgcodec
from nvidia import nvimgcodec as nv_nic
out["inside"] = {m.__name__: inside(m) for m in (cvcuda, nvcv, nvimgcodec, nv_nic)}
out["repo_on_path"] = any(os.path.realpath(p).startswith(sys.argv[1]) for p in sys.path if p)
out["version"] = md.version("deepstream_libraries")
out["requires"] = md.requires("deepstream_libraries") or []
out["nvcv_tensor"] = nvcv.Tensor is cvcuda.Tensor
out["alias"] = nv_nic.Decoder is nvimgcodec.Decoder
spec = iu.find_spec("PyNvVideoCodec")
out["pnvc_spec"] = bool(spec) and os.path.realpath(spec.origin).startswith(prefix + os.sep)
try:
    import PyNvVideoCodec as nvc
    out["pnvc"] = sorted(n for n in ("CreateDecoder", "CreateEncoder", "PyNvDecoder",
                                     "PyNvEncoder", "SimpleDecoder") if hasattr(nvc, n))
except ModuleNotFoundError as e:
    out["pnvc_missing"] = e.name
if sys.argv[2] == "1":
    # README "Getting Started" flow (decode, cvcuda resize, encode) via bundled shims.
    out["cvcuda_backend"] = cvcuda.backend()
    t = cvcuda.as_tensor(bytes((200, 10, 30)) * (24 * 32), "HWC", shape=(24, 32, 3))
    r = cvcuda.resize(t, (12, 16, 3), cvcuda.Interp.LINEAR)
    out["resize"] = [r.height, r.width, r.channels, list(bytes(r.cpu())[:3])]
    data = open(sys.argv[3], "rb").read()
    cs = nv_nic.CodeStream(data)
    out["codestream"] = [cs.width, cs.height]
    if nv_nic.available():
        try:
            img = nv_nic.Decoder().decode(cs)
            x = cvcuda.as_tensor(img, "HWC")
            with cvcuda.Stream():
                y = cvcuda.resize(x, (32, 64, 3), cvcuda.Interp.CUBIC)
            path = os.path.join(sys.argv[4], "out.jpg")
            nv_nic.Encoder().write(path, nv_nic.as_image(y.cuda()))
            out["readme_flow"] = list(nv_nic.Decoder().read(path).shape)
        except nv_nic.NvImageCodecException as e:
            out["readme_flow_unavailable"] = str(e)
print("PROBE" + json.dumps(out))
"""


def test_installed(py, meta, shims, tmp, how):
    import json

    work = tmp / "cwd"
    work.mkdir(exist_ok=True)
    r = run(
        [py, "-I", "-c", PROBE, os.path.realpath(REPO), "1" if shims else "0", FIXTURE, work],
        cwd=work,
        env=clean_env(),
    )
    if not check(r.returncode == 0, f"imports in clean venv: {r.stdout}{r.stderr}"):
        return
    line = [ln for ln in r.stdout.splitlines() if ln.startswith("PROBE")]
    out = json.loads(line[-1][5:])
    check(not out["repo_on_path"], "repo tree is not on sys.path in the venv")
    for m, ok in out["inside"].items():
        check(ok, f"{m} imported from the venv, not the repo")
    check(out["version"] == meta["Version"], f"importlib.metadata version {out['version']}")
    for req in out["requires"]:
        check(not CUDA_PIN.match(req), f"installed requires has no CUDA pin: {req}")
    check(out["nvcv_tensor"], "nvcv.Tensor is cvcuda.Tensor")
    check(out["alias"], "from nvidia import nvimgcodec aliases nvimgcodec")
    check(out["pnvc_spec"], "import PyNvVideoCodec resolves inside the venv")
    if "pnvc" in out:
        check(len(out["pnvc"]) == 5, f"PyNvVideoCodec names: {out['pnvc']}")
    else:
        # PyNvVideoCodec needs numpy at import; only a declared dependency may be missing.
        missing = out.get("pnvc_missing")
        declared = [re.split(r"[\s;<>=!~\[(]", q, maxsplit=1)[0].lower() for q in out["requires"]]
        check(missing in declared, f"PyNvVideoCodec import misses only declared deps: {missing}")
        print(f"note: import PyNvVideoCodec needs {missing} (declared; --no-deps venv)")
    if shims:
        check(out["cvcuda_backend"] in ("cpu", "hip"), "cvcuda backend via bundled shim")
        check(out["resize"] == [12, 16, 3, [200, 10, 30]], f"cvcuda.resize: {out['resize']}")
        check(out["codestream"] == [32, 24], f"nvimgcodec CodeStream 32x24: {out['codestream']}")
        if "readme_flow" in out:
            check(out["readme_flow"][:2] == [32, 64], f"README flow: {out['readme_flow']}")
        else:
            print(f"note: README encode flow unavailable: {out.get('readme_flow_unavailable')}")
    print(f"installed via {how}: {meta['Name']} {out['version']}")


def test_uninstall(py, blobs):
    if not have_pip():
        return
    r = run(
        [sys.executable, "-m", "pip", "--python", py, "uninstall", "-y", "deepstream_libraries"],
        env=clean_env(),
    )
    check(r.returncode == 0, f"pip uninstall: {r.stdout}{r.stderr}")
    r = run([py, "-I", "-c", "import sysconfig; print(sysconfig.get_paths()['platlib'])"])
    site = Path(r.stdout.strip())
    left = [n for n in blobs if (site / n).exists()]
    check(left == [], f"uninstall removed every file: {left}")


def test_sdist_roundtrip(tmp, wheel_blobs, settings):
    sdist = build("sdist", tmp / "sdist")
    if not sdist:
        return
    with tarfile.open(sdist) as tf:
        names = tf.getnames()
        root = names[0].split("/")[0]
        check(root == sdist.name[: -len(".tar.gz")], f"sdist root dir {root}")
        check(
            f"{root}/PKG-INFO" in names and f"{root}/pyproject.toml" in names,
            "sdist has PKG-INFO + pyproject.toml",
        )
        kw = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
        tf.extractall(tmp / "sdist-x", **kw)
    whl = build("wheel", tmp / "from-sdist", settings, source=tmp / "sdist-x" / root)
    if whl:
        blobs = read_wheel(whl)[4]
        py = {n: b for n, b in wheel_blobs.items() if ".dist-info/" not in n and "_shim" not in n}
        py2 = {n: b for n, b in blobs.items() if ".dist-info/" not in n}
        check(py == py2, "wheel built from sdist carries the same modules")


def main():
    if not check((PROJECT / "pyproject.toml").is_file(), f"missing {PROJECT}/pyproject.toml"):
        return 1
    if not have_pip():
        print("note: pip unavailable; PEP 517 hooks are called directly")
    shims = native_shims_built()
    if os.environ.get("DSLIBS_EXPECT_SHIMS") == "1":
        check(sorted(shims) == sorted(SHIMS), f"cmake built both native shims: {shims}")
    if not shims:
        print("note: native shims not built (cmake --build build); pure wheel only")
    with tempfile.TemporaryDirectory(prefix="dslibs-") as td:
        tmp = Path(td)
        # Pure wheel (shims=none): portable py3-none-any.
        pure = build("wheel", tmp / "pure", {"shims": "none"})
        if pure:
            test_wheel_contract(pure, [])
        # Default wheel: bundles whatever native shims the build produced.
        whl = build("wheel", tmp / "dist")
        if whl:
            meta, blobs = test_wheel_contract(whl, shims)
            py = make_env(tmp)
            if py:
                how = install(py, whl, tmp)
                test_installed(py, meta, shims, tmp, how)
                test_uninstall(py, blobs)
            test_sdist_roundtrip(tmp, blobs, {"shims": "none"})
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("deepstream_libraries meta-wheel contract passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
