"""One asynchronous, framed request at a time. Each worker owns one file."""

import json
import os
import tempfile
from pathlib import Path

import ztos
from PySide6.QtCore import QObject, QProcess, QTimer, Signal


class Engine(QObject):
    result = Signal(dict)
    failed = Signal(str)

    def __init__(self, parent):
        super().__init__(parent)
        self.worker = QProcess(self)
        self.worker.readyReadStandardOutput.connect(self.read)
        self.worker.errorOccurred.connect(self.error)
        self.worker.finished.connect(self.ended)
        self.timer = QTimer(self, singleShot=True, interval=30000)
        self.timer.timeout.connect(lambda: self.abort("Worker timed out"))
        self.pending = False
        self.seq = self.rev = 0
        self.buffer = bytearray()
        self.temp = None
        self.stopped = False

    def start(self):
        override = os.getenv("ZTOFFICE_WORKER")
        if override:
            path = Path(override)
        elif "!" in os.environ.get("ZTOS_APP_ROOT", ""):
            self.temp = tempfile.TemporaryDirectory(prefix="engine-", dir=state())
            path = Path(self.temp.name) / "worker"
            path.write_bytes(ztos.resource("worker-native"))
            path.chmod(0o700)
        else:
            path = Path(__file__).resolve().parents[1] / "target/release/ztoffice-worker"
        self.worker.start(str(path), [])

    def send(self, op, **kwargs):
        if self.pending or self.stopped:
            return
        self.seq += 1
        payload = json.dumps(
            dict(op=op, id=self.seq, rev=self.rev, **kwargs), ensure_ascii=False
        ).encode()
        self.pending = True
        self.timer.start()
        self.worker.write(len(payload).to_bytes(4, "big") + payload)

    def read(self):
        self.buffer.extend(self.worker.readAllStandardOutput().data())
        if len(self.buffer) < 4:
            return
        size = int.from_bytes(self.buffer[:4], "big")
        if size > 16 << 20:
            return self.abort("Worker response too large")
        if len(self.buffer) < size + 4:
            return
        reply = json.loads(self.buffer[4 : 4 + size])
        self.buffer.clear()
        self.timer.stop()
        self.pending = False
        if reply["id"] != self.seq:
            return self.abort("Unexpected worker response")
        if "error" in reply:
            return self.failed.emit(reply["error"])
        self.rev = reply["rev"]
        self.result.emit(reply)

    def error(self, *_):
        self.abort(self.worker.errorString())

    def ended(self, *_):
        self.abort("Bureau engine stopped")

    def abort(self, reason):
        if not self.stopped:
            self.stop()
            self.failed.emit(reason)

    def stop(self):
        self.stopped = True
        self.pending = False
        self.timer.stop()
        if self.worker.state() != QProcess.NotRunning:
            self.worker.kill()
            self.worker.waitForFinished(1000)
        if self.temp:
            self.temp.cleanup()


def state():
    directory = Path(os.getenv("XDG_STATE_HOME") or Path.home() / ".local/state") / "ztoffice"
    directory.mkdir(mode=0o700, exist_ok=True, parents=True)
    return directory
