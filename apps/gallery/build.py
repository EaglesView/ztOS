"""Builds the gallery: its compiled parts, for the phone or this computer, then
the app itself with the SDK. The search models are not in the app (150 MB):
`build.py models` fetches them into build/search, to go in
~/.local/share/ztos/data/ca.ztos.gallery/search on the phone."""

import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUILD, RUNTIME = ROOT / "build", ROOT / "runtime"
ORT = "1.23.2"
ORT_HASH = {"aarch64": "7c63c73560ed76b1fac6cff8204ffe34fe180e70d6582b5332ec094810241e5c",
            "x64": "1fa4dcaef22f6f7d5cd81b28c2800414350c10116f5fdd46a2160082551c5f9b"}
U2NET = ("https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2netp.onnx",
         "309c8469258dda742793dce0ebea8e6dd393174f89934733ecc8b14c76f4ddd8")
# OpenAI's CLIP ViT-B/32 (MIT), as eight-bit ONNX
CLIP = "https://huggingface.co/Xenova/clip-vit-base-patch32/resolve/6b7c523703ae26e39be4b03774966f8571c7f523/"
SEARCH = {"image.onnx": ("onnx/vision_model_quantized.onnx", "583fd1110a514667812fee7d684952aaf82a99b959760c8d7dca7e0ab9839299"), "text.onnx": ("onnx/text_model_quantized.onnx", "73baab855d406190da9faa498cfedf65f15cf309f4cc7385b7b032e6d08e5c3a"),
          "vocab.json": ("vocab.json", "5047b556ce86ccaf6aa22b3ffccfc52d391ea4accdab9c2f2407da5b742d4363"), "merges.txt": ("merges.txt", "9fd691f7c8039210e0fced15865466c65820d09b63988b0174bfe25de299051a")}


def fetch(path: Path, url: str, digest: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        part = path.with_name(path.name + ".part")
        subprocess.run(["curl", "-fsSL", "--retry", "2", url, "-o", str(part)], check=True)
        part.rename(path)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise SystemExit(f"not the file it should be: {path}")


def compiled(target: str):
    cpu = "aarch64" if target == "aarch64" or platform.machine() == "aarch64" else "x64"
    name = f"onnxruntime-linux-{cpu}-{ORT}"
    fetch(BUILD / f"{name}.tgz", f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT}/{name}.tgz", ORT_HASH[cpu])
    if not (BUILD / name).is_dir():
        with tarfile.open(BUILD / f"{name}.tgz") as tar:
            tar.extractall(BUILD, filter="data")
    fetch(BUILD / "u2netp.onnx", *U2NET)
    RUNTIME.mkdir(exist_ok=True)
    shutil.copy2(BUILD / "u2netp.onnx", RUNTIME)
    shutil.copy2(BUILD / name / "lib/libonnxruntime.so.1", RUNTIME)
    (ROOT / "licences").mkdir(exist_ok=True)
    shutil.copy2(BUILD / name / "LICENSE", ROOT / "licences/onnxruntime")
    cc = ["cc"]
    if cpu == "aarch64" and platform.machine() != "aarch64":
        cc = [os.environ.get("ZIG", "zig"), "cc", "-target", "aarch64-linux-gnu.2.35"]
    flags = ["-O3", "-Wall", "-Wextra", "-std=gnu11"]
    subprocess.run([*cc, *flags, "-I", BUILD / name / "include", ROOT / "native/brain.c", "-L", BUILD / name / "lib",
                    "-lonnxruntime", "-lm", "-Wl,-rpath,$ORIGIN", "-o", RUNTIME / "brain"], check=True)
    subprocess.run([*cc, *flags, "-ffast-math", "-fPIC", "-shared", ROOT / "native/pixels.c", "-lm", "-o", RUNTIME / "libpixels.so"], check=True)


def models():
    for name, (path, digest) in SEARCH.items():
        fetch(BUILD / "search" / name, CLIP + path, digest)


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("what", choices=["host", "aarch64", "models"])
    args.add_argument("--parts", action="store_true", help="only the compiled parts")
    opt = args.parse_args()
    if opt.what == "models":
        models()
    else:
        compiled(opt.what)
        if not opt.parts:
            subprocess.run([ROOT.parents[1] / "sdk/bin/ztos-sdk", "build", "--target", opt.what], cwd=ROOT, check=True)
