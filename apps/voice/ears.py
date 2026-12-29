"""The microphone and the recognition (Vosk), both on the phone. No Qt in here."""

import array
import ctypes as C
import json
import math
import os
import queue
import shlex
import statistics
import subprocess
import threading
import time
import wave
from pathlib import Path

RATE, BLOCK = 16000, 800                # 50 ms of sound at a time
SECONDS = BLOCK / RATE
LOUDER = 9.0                            # dB over the room that count as a voice
QUIET_ENDS = 0.7                        # s of quiet that end a phrase
SAME_ENDS = 1.5                         # s without a new word that end it, in a loud room
LONGEST, NOBODY = 12.0, 8.0
HUMS = {"", "huh", "the", "a", "uh"}    # what the model makes of mere noise
MODEL = Path("~/.local/share/ztos/speech/vosk-model-small-en-us-0.15").expanduser()
# --raw: without it the sound comes as an .au file, its bytes the other way round
MIC = f"pw-record --rate {RATE} --channels 1 --format s16 --latency 50ms --raw -"


def measure(block: bytes) -> tuple:
    """How loud (dB under the loudest there is), the peak, and samples cut off."""
    s = array.array("h", block)
    if not s:
        return -96.0, 0, 0
    mean = sum(s) / len(s)
    power = sum(v * v for v in s) / len(s) - mean * mean
    peak = max(max(s), -min(s))
    cut = sum(1 for v in s if v >= 32700 or v <= -32700) if peak >= 32700 else 0
    return (10 * math.log10(power / 32768 ** 2) if power > 0.3 else -96.0), peak, cut


class Speech:
    def __init__(self, model: Path = MODEL):
        lib = self.lib = C.CDLL("libvosk.so")
        ptr, text = C.c_void_p, C.c_char_p
        for name, result, args in (
                ("model_new", ptr, [text]), ("model_free", None, [ptr]),
                ("recognizer_new", ptr, [ptr, C.c_float]),
                ("recognizer_new_grm", ptr, [ptr, C.c_float, text]),
                ("recognizer_accept_waveform", C.c_int, [ptr, text, C.c_int]),
                ("recognizer_result", text, [ptr]), ("recognizer_partial_result", text, [ptr]),
                ("recognizer_final_result", text, [ptr]), ("recognizer_free", None, [ptr])):
            f = getattr(lib, "vosk_" + name)
            f.restype, f.argtypes = result, args
        lib.vosk_set_log_level(-1)
        self.model = lib.vosk_model_new(str(model).encode())
        if not self.model:
            raise OSError(f"no speech model in {model}")

    def open(self, words=None) -> "Hearing":
        return Hearing(self, words)


class Hearing:
    """One phrase, as it comes in."""

    def __init__(self, speech: Speech, words=None):
        self.lib = speech.lib
        if words:
            grammar = json.dumps([" ".join(words), "[unk]"]).encode()
            self.rec = self.lib.vosk_recognizer_new_grm(speech.model, RATE, grammar)
        else:
            self.rec = self.lib.vosk_recognizer_new(speech.model, RATE)
        self.done = []

    def add(self, block: bytes) -> str:
        if self.lib.vosk_recognizer_accept_waveform(self.rec, block, len(block)):
            self.done.append(json.loads(self.lib.vosk_recognizer_result(self.rec))["text"])
            return self.text()
        return self.text(json.loads(self.lib.vosk_recognizer_partial_result(self.rec))["partial"])

    def text(self, more: str = "") -> str:
        return " ".join(t for t in (*self.done, more) if t)

    def end(self) -> str:
        last = json.loads(self.lib.vosk_recognizer_final_result(self.rec))["text"]
        self.lib.vosk_recognizer_free(self.rec)
        self.rec = None
        return self.text(last)


class Ears(threading.Thread):
    """Holds the microphone while it lives. tell(kind, data) is called from this
    thread: ready, level, room, partial, heard, nobody, failed."""

    def __init__(self, tell, words, model: Path = MODEL, mic: str = ""):
        super().__init__(daemon=True)
        self.tell, self.words, self.model = tell, words, model
        self.mic = mic or os.environ.get("VOICE_MIC") or MIC
        self.asked = queue.Queue()
        self.blocks = queue.Queue()
        self.stopping = threading.Event()
        self.proc = None
        self.floor = -60.0

    def room(self):
        self.asked.put("room")

    def phrase(self):
        self.asked.put("phrase")

    def idle(self):
        self.asked.put("idle")

    def stop(self):
        self.stopping.set()
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()

    def _read(self):
        while not self.stopping.is_set():
            block = self.proc.stdout.read(BLOCK * 2)
            if not block or len(block) < BLOCK * 2:
                break
            self.blocks.put((time.monotonic(), block))
        self.blocks.put((0, b""))

    def run(self):
        try:
            self._run()
        except Exception as e:
            if not self.stopping.is_set():
                self.tell("failed", str(e))
        finally:
            self.stop()
            if self.proc:
                self.proc.wait()

    def _run(self):
        speech = Speech(self.model)
        speech.open(self.words).end()       # the first one is slow
        if self.stopping.is_set():
            return
        self.proc = subprocess.Popen(shlex.split(self.mic), stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL)
        if self.stopping.is_set():
            return self.proc.terminate()
        threading.Thread(target=self._read, daemon=True).start()
        self.tell("ready", None)
        doing, state = "idle", None
        while not self.stopping.is_set():
            at, block = self.blocks.get()
            if self.stopping.is_set():
                return
            if not block:
                raise OSError("the microphone stopped")
            try:
                doing = self.asked.get_nowait()
                state = {"room": Room, "phrase": Phrase}.get(doing, lambda *_: None)(self, speech)
            except queue.Empty:
                pass
            loud = measure(block)
            self.tell("level", (loud[0], self.floor))
            if state and state.add(at, block, loud):
                state = None


class Room:
    """Three seconds of nobody speaking."""

    def __init__(self, ears, speech):
        self.ears, self.levels, self.skip = ears, [], 8     # (the microphone's own click)

    def add(self, at, block, loud) -> bool:
        if self.skip:
            self.skip -= 1
            return False
        self.levels.append(loud[0])
        if len(self.levels) * SECONDS < 3:
            return False
        self.ears.floor = statistics.median(self.levels)
        self.ears.tell("room", {"floor_db": round(self.ears.floor, 1), "loudest_db": round(max(self.levels), 1)})
        return True


class Phrase:
    def __init__(self, ears, speech):
        self.ears, self.speech = ears, speech
        self.free = speech.open()
        self.sound, self.levels = [], []
        self.peak = self.cut = self.run = 0
        self.begun, self.text = False, ""
        self.voice_at = self.word_at = 0.0
        self.voice_n = self.word_n = 0

    def add(self, at, block, loud) -> bool:
        level, peak, cut = loud
        self.sound.append(block)
        self.levels.append(level)
        self.peak, self.cut = max(self.peak, peak), self.cut + cut
        n = len(self.sound)
        text = self.free.add(block)
        if text != self.text:
            self.text, self.word_n = text, n
            self.ears.tell("partial", text)
        if level > self.ears.floor + LOUDER:
            self.run += 1
            self.voice_at, self.voice_n = at, n
        else:
            self.run = 0
        if self.run >= 3 or self.text not in HUMS:
            self.begun = True
        if not self.begun:
            if n * SECONDS < NOBODY:
                return False
            self.free.end()
            self.ears.tell("nobody", None)
            return True
        quiet = (n - max(self.voice_n, 1)) * SECONDS
        same = (n - self.word_n) * SECONDS if self.text not in HUMS else 0
        if not (quiet >= QUIET_ENDS and self.voice_n or same >= SAME_ENDS or n * SECONDS >= LONGEST):
            return False
        text = self.free.end()
        now = time.monotonic()
        waited = now - (self.voice_at or at)
        ours = self.speech.open(self.ears.words)
        for b in self.sound:
            ours.add(b)
        ours = ours.end().replace("[unk]", "").strip()
        took = time.monotonic() - now
        voiced = sorted(x for x in self.levels if x > self.ears.floor + LOUDER) or [self.ears.floor]
        self.ears.tell("heard", {
            "free": text, "ours": " ".join(ours.split()), "seconds": round(n * SECONDS, 2),
            "answer_s": round(waited, 2), "ours_took_s": round(took, 2),
            "voice_db": round(statistics.median(voiced), 1), "floor_db": round(self.ears.floor, 1),
            "peak_db": round(20 * math.log10(max(self.peak, 1) / 32768), 1), "cut_samples": self.cut,
            "sound": b"".join(self.sound)})
        return True


def save(path: Path, sound: bytes):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(sound)
