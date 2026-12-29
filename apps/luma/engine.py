"""Offline inference with a private, single-slot llama.cpp process."""

import hashlib
import http.client
import json
import os
import platform
import shutil
import socket
import subprocess
import tempfile
import time
import urllib.request
import zipfile
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Model:
    title: str
    size: int
    repo: str
    file: str
    digest: str

    def path(self):
        installed = data() / "models" / self.file
        root = os.environ.get("ZTOS_APP_ROOT", "")
        if "!" in root and not installed.exists():
            portable = Path(root.rsplit("!", 1)[0]).parent / "models" / self.file
            if portable.is_file() and portable.stat().st_size == self.size:
                return portable
        return installed


VISION_REPO = "LiquidAI/LFM2.5-VL-1.6B-GGUF/resolve/36fc16bc95133424921bcc3da009e83b2f23ffb5"
VISION = Model(
    "LFM2.5-VL · 1.6B",
    730896256,
    VISION_REPO,
    "LFM2.5-VL-1.6B-Q4_K_M.gguf",
    "aefc3c97c9eb30d9c0dd6af4c38250f5f5106b57c8cf92de7914c7d0a9c94da2",
)
PROJECTOR = Model(
    "Vision",
    583109888,
    VISION_REPO,
    "mmproj-LFM2.5-VL-1.6b-Q8_0.gguf",
    "2ce89e610c56f3198ece2b86cf61743a08b9307279c89125eb2412ebb908689d",
)

MODELS = (
    Model(
        "LFM2.5 · 1.2B",
        730895168,
        "LiquidAI/LFM2.5-1.2B-Instruct-GGUF/resolve/8ed288026e23958ad9dfa92d53ed773a8eee7125",
        "LFM2.5-1.2B-Instruct-Q4_K_M.gguf",
        "b1b3de114215d9507409a662a501a631095a479a419584e8a2ded6304b19b4f5",
    ),
    Model(
        "Qwen3.5 · 2B",
        1280835840,
        "unsloth/Qwen3.5-2B-GGUF/resolve/f6d5376be1edb4d416d56da11e5397a961aca8ae",
        "Qwen3.5-2B-Q4_K_M.gguf",
        "aaf42c8b7c3cab2bf3d69c355048d4a0ee9973d48f16c731c0520ee914699223",
    ),
    VISION,
)


def parts(model):
    return (model, PROJECTOR) if model == VISION else (model,)


def installed(part):
    path = part.path()
    return path.is_file() and path.stat().st_size == part.size


def ready(model):
    return all(installed(p) for p in parts(model))


def prepare(model, progress, stop):
    for part in parts(model):
        if not stop.is_set() and not installed(part):
            download(part, lambda size, name=part.title: progress(name + " · " + size), stop)


def data():
    return Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "luma"


def download(model, progress, stop):
    dest = model.path()
    dest.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    if shutil.disk_usage(dest.parent).free < model.size + 64 * 1024**2:
        raise OSError("Insufficient space for this model.")
    digest = hashlib.sha256()
    total = 0
    with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as out:
        tmp = Path(out.name)
        try:
            url = f"https://huggingface.co/{model.repo}/{model.file}"
            with urllib.request.urlopen(url, timeout=20) as response:
                while chunk := response.read(512 * 1024):
                    if stop.is_set():
                        return
                    total += len(chunk)
                    if total > model.size:
                        raise ValueError("Model larger than expected.")
                    out.write(chunk)
                    digest.update(chunk)
                    progress(f"{total // 1000000} / {model.size // 1000000} MB")
            if total != model.size or digest.hexdigest() != model.digest:
                raise ValueError("Model verification failed. Please download again.")
            out.close()
            tmp.replace(dest)
        finally:
            tmp.unlink(missing_ok=True)


def executable():
    root = os.environ.get("ZTOS_APP_ROOT", str(Path(__file__).parent))
    if "!" not in root:
        stage = Path(root) / "runtime"
        host = "arm64" if platform.machine() == "aarch64" else "x64"
        if (stage / "arch").exists() and (stage / "arch").read_text() == host:
            return stage / "llama-server"
        archive, folder = Path(root) / "dist/zorro-host", "app"
        if not archive.exists():
            raise RuntimeError("Run python3 build.py host to prepare the local runtime.")
    else:
        archive, folder = root.rsplit("!", 1)
    cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "luma"
    target = cache / ("zorro-0.2.0-" + platform.machine())
    if not (target / "llama-server").is_file():
        cache.mkdir(parents=True, exist_ok=True, mode=0o700)
        with tempfile.TemporaryDirectory(dir=cache) as tmp, zipfile.ZipFile(archive) as z:
            stage = Path(tmp) / "runtime"
            stage.mkdir()
            for item in z.namelist():
                if item.startswith(folder + "/runtime/") and not item.endswith("/"):
                    with z.open(item) as src, (stage / Path(item).name).open("wb") as out:
                        shutil.copyfileobj(src, out)
            for tool in ("llama-server", "cutout"):
                (stage / tool).chmod(0o700)
            try:
                stage.rename(target)
            except OSError:
                if not (target / "llama-server").is_file():
                    raise
    return target / "llama-server"


class Local(http.client.HTTPConnection):
    def __init__(self, path, timeout):
        super().__init__("localhost", timeout=timeout)
        self.path = path

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self.path)


def stream(response):
    if response.status != 200:
        raise ValueError(f"Local model error ({response.status}). Try a shorter question.")
    for raw in response:
        if not raw.startswith(b"data:"):
            continue
        payload = raw[5:].strip()
        if payload == b"[DONE]":
            return
        packet = json.loads(payload)
        if "error" in packet:
            raise ValueError("Inference failed. Try a shorter question.")
        for choice in packet.get("choices", []):
            text = choice.get("delta", {}).get("content")
            if text:
                yield text
            if choice.get("finish_reason") == "length":
                yield "\n\n*Reply limit reached.*"
    raise ConnectionError("The local model stopped before finishing.")


class Engine:
    def __init__(self):
        self.process = self.temp = self.model = None

    def close(self):
        if self.process:
            if self.process.poll() is None:
                self.process.terminate()
                try:
                    self.process.wait(1)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait()
            self.process = None
        if self.temp:
            self.temp.cleanup()
            self.temp = None

    def start(self, model, stop, status):
        if self.process and self.model == model and self.process.poll() is None:
            return
        self.close()
        status("Loading " + model.title)
        if not ready(model):
            raise FileNotFoundError("Choose a model to download first.")
        binary = executable()
        self.temp = tempfile.TemporaryDirectory(prefix="luma-")
        self.address = str(Path(self.temp.name) / "ai.sock")
        self.model = model
        args = [
            binary,
            "--host",
            self.address,
            "--offline",
            "--no-ui",
            *(["--mmproj", PROJECTOR.path()] if model == VISION else ["--no-mmproj"]),
            "-m",
            model.path(),
            "--reasoning",
            "off",
            "--cache-ram",
            "0",
            "-ngl",
            "0",
            "-np",
            "1",
            "-c",
            "4096",
            "-t",
            "4",
            "--no-warmup",
        ]
        self.process = subprocess.Popen(
            args,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            cwd=binary.parent,
        )
        until = time.monotonic() + 100
        while not stop.wait(0.08):
            if self.process.poll() is not None:
                raise RuntimeError("Local engine could not load the model. Check RAM and runtime.")
            if time.monotonic() > until:
                raise TimeoutError("The model took too long to load.")
            conn = Local(self.address, timeout=2)
            try:
                conn.request("GET", "/health")
                code = conn.getresponse().status
                if code == 200:
                    return
                if code != 503:
                    raise RuntimeError(f"Local engine health check failed ({code}).")
            except (FileNotFoundError, ConnectionRefusedError, TimeoutError):
                pass
            finally:
                conn.close()

    def reply(self, model, messages, stop, status):
        self.start(model, stop, status)
        if stop.is_set():
            return
        status("Thinking…")
        payload = {
            "messages": messages,
            "stream": True,
            "max_tokens": 512,
            "temperature": 0.1,
            "top_k": 50,
            "repeat_penalty": 1.05,
        }
        if model == MODELS[1]:
            payload.update(temperature=0.7, top_k=20, top_p=0.8, repeat_penalty=1.0)
        conn = Local(self.address, timeout=180)
        try:
            conn.request(
                "POST",
                "/v1/chat/completions",
                json.dumps(payload),
                {"Content-Type": "application/json"},
            )
            yield from stream(conn.getresponse())
        finally:
            conn.close()
