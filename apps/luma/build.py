"""Bundle a pinned CPU runtime with the SDK app. Chat weights stay outside the executable."""

import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
VERSION = "b13774"
HASHES = {
    "arm64": "d3c1816d111a9bf634f62e5077af908c2653dabb433d86dce354299fdc172a2e",
    "x64": "3f7482989272498f94dd3759f2fd598a26a870082182c38808f1c4467baf80da",
}
NEEDED = (
    "llama-server",
    "libllama-server-impl.so",
    "libllama-common.so.1",
    "libllama.so.1",
    "libggml.so.1",
    "libggml-base.so.1",
    "libmtmd.so.1",
    "LICENSE",
)


ORT = "1.23.2"
ORT_HASH = {
    "aarch64": "7c63c73560ed76b1fac6cff8204ffe34fe180e70d6582b5332ec094810241e5c",
    "x64": "1fa4dcaef22f6f7d5cd81b28c2800414350c10116f5fdd46a2160082551c5f9b",
}


def fetch(path, url, digest):
    if not path.exists():
        subprocess.run(["curl", "-fsSL", "--retry", "2", url, "-o", str(path)], check=True)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise SystemExit(f"Invalid download: {path}")


def build_cutout(arch, base, stage):
    cpu = "aarch64" if arch == "arm64" else "x64"
    name = f"onnxruntime-linux-{cpu}-{ORT}"
    archive = base / (name + ".tgz")
    fetch(
        archive,
        f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT}/{archive.name}",
        ORT_HASH[cpu],
    )
    with tarfile.open(archive) as tar:
        tar.extractall(base, filter="data")
    runtime = base / name
    weights = base / "u2netp.onnx"
    fetch(
        weights,
        "https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2netp.onnx",
        "309c8469258dda742793dce0ebea8e6dd393174f89934733ecc8b14c76f4ddd8",
    )
    shutil.copy2(weights, stage / weights.name)
    shutil.copy2(runtime / "lib/libonnxruntime.so.1", stage / "libonnxruntime.so.1")
    for text in ("LICENSE", "ThirdPartyNotices.txt"):
        shutil.copy2(runtime / text, stage / ("ORT-" + text))
    cc = ["cc"]
    if cpu == "aarch64" and platform.machine() != "aarch64":
        cc = [os.environ.get("ZIG", "zig"), "cc", "-target", "aarch64-linux-gnu.2.35"]
    subprocess.run(
        [
            *cc,
            "-O2",
            "-Wall",
            "-std=c11",
            "-I",
            runtime / "include",
            ROOT / "cutout.c",
            "-L",
            runtime / "lib",
            "-lonnxruntime",
            "-Wl,-rpath,$ORIGIN",
            "-o",
            stage / "cutout",
        ],
        check=True,
    )


def build(target, local=None):
    arch = "arm64" if target == "aarch64" or platform.machine() == "aarch64" else "x64"
    base = ROOT / "build"
    base.mkdir(exist_ok=True)
    filename = f"llama-{VERSION}-bin-ubuntu-{arch}.tar.gz"
    bundle = local or base / filename
    fetch(
        bundle,
        f"https://github.com/ggml-org/llama.cpp/releases/download/{VERSION}/{filename}",
        HASHES[arch],
    )
    stage = ROOT / "runtime"
    stage.mkdir(exist_ok=True)
    build_cutout(arch, base, stage)
    for old in stage.glob("libggml-cpu-*.so"):
        old.unlink()
    # Follow links only inside the verified archive. Package regular files so the
    # SDK runtime never has to resolve symlinks out of its executable.
    with tarfile.open(bundle) as archive:
        for member in archive.getmembers():
            name = Path(member.name).name
            if name in NEEDED or (name.startswith("libggml-cpu-") and name.endswith(".so")):
                with archive.extractfile(member) as src, (stage / name).open("wb") as out:
                    shutil.copyfileobj(src, out)
    (stage / "llama-server").chmod(0o755)
    (stage / "arch").write_text(arch)
    sdk = ROOT.parents[1] / "sdk/bin/ztos-sdk"
    subprocess.run([sdk, "build", "--target", target], cwd=ROOT, check=True)
    shutil.copy2(ROOT / "dist/ca.ztos.luma", ROOT / f"dist/zorro-{target}")


if __name__ == "__main__":
    args = argparse.ArgumentParser()
    args.add_argument("target", choices=["host", "aarch64"])
    args.add_argument("--archive", type=Path)
    opt = args.parse_args()
    build(opt.target, opt.archive)
