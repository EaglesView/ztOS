"""One cancellable UI operation with queued signals for the main thread."""

import threading

from PySide6.QtCore import QThread, Signal


class Job(QThread):
    progress = Signal(str)
    chunk = Signal(str)

    def __init__(self, work):
        super().__init__()
        self.work = work
        self.stop = threading.Event()
        self.error = ""
        self.value = None

    def run(self):
        try:
            self.value = self.work(self)
        except Exception as exc:  # noqa: BLE001 - propagate worker errors to the UI
            self.error = str(exc) or type(exc).__name__
