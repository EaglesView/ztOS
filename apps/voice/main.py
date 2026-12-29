"""Voice: shows people what to say, and finds out how well the phone hears
them. Nothing is carried out yet, and nothing leaves the phone."""

import json
import os
import shutil
from pathlib import Path

import ears
import phrases
import ztos
from PySide6.QtCore import QObject, QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QGuiApplication, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import QApplication, QLabel, QSizePolicy, QWidget

app = ztos.App()
DATA = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "ztos/data/ca.ztos.voice/voice-test"
SOUNDS, RESULTS = DATA / "recordings", DATA / "results.json"


class Results(dict):
    """What was heard, as text and numbers. The recordings are apart."""

    def __init__(self):
        try:
            super().__init__(json.loads(RESULTS.read_text()))
        except (OSError, ValueError):
            super().__init__()

    def save(self):
        DATA.mkdir(mode=0o700, parents=True, exist_ok=True)
        part = RESULTS.with_suffix(".part")
        part.write_text(json.dumps(self, indent=1))
        part.replace(RESULTS)

    def of(self, key) -> dict:
        return self.setdefault(key, {"room": None, "said": {}})

    def score(self, key) -> tuple:
        said = self.get(key, {}).get("said", {}).values()
        return len(said), sum(s["free_ok"] for s in said), sum(s["ours_ok"] for s in said)


results = Results()


class Told(QObject):
    """From the listening thread to the screen's."""
    said = Signal(str, object)


class Ring(QWidget):
    """A microphone in a ring that follows the voice."""

    def __init__(self):
        super().__init__()
        self.setFixedHeight(168)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.on, self.mark, self.to, self.at = False, "", 0.0, 0.0
        self.timer = QTimer(self, interval=16)
        self.timer.timeout.connect(self.step)

    def listen(self, on: bool, mark: str = ""):
        self.on, self.mark = on, mark
        if not on:
            self.to = 0.0
        self.timer.start()
        self.update()

    def level(self, db: float, floor: float):
        self.to = max(0.0, min(1.0, (db - floor - 3) / 32)) if self.on else 0.0
        self.timer.start()

    def step(self):
        self.at += (self.to - self.at) * (0.35 if self.to > self.at else 0.12)
        if abs(self.to - self.at) < 0.004:
            self.at = self.to
            self.timer.stop()
        self.update()

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        c, r, accent = QPointF(self.width() / 2, self.height() / 2), 42.0, ztos.accent()
        if self.on:
            glow = QColor(accent)
            for k, a in ((1.0, 60), (0.55, 110)):
                glow.setAlpha(a)
                p.setPen(Qt.NoPen)
                p.setBrush(glow)
                p.drawEllipse(c, r + 38 * self.at * k, r + 38 * self.at * k)
        p.setBrush(accent if self.on or self.mark == "yes" else QColor(40, 40, 40))
        p.setPen(QPen(QColor("white"), 2.5) if self.on else Qt.NoPen)
        p.drawEllipse(c, r, r)
        p.setPen(QPen(QColor("white"), 3.4, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        p.setBrush(Qt.NoBrush)
        p.translate(c)
        if self.mark == "yes":
            p.drawPolyline([QPointF(-14, 1), QPointF(-4, 12), QPointF(15, -11)])
        elif self.mark == "no":
            p.drawLine(QPointF(-10, -10), QPointF(10, 10))
            p.drawLine(QPointF(10, -10), QPointF(-10, 10))
        else:
            p.drawRoundedRect(QRectF(-7, -20, 14, 26), 7, 7)
            path = QPainterPath(QPointF(-14, -3))
            path.cubicTo(-14, 17, 14, 17, 14, -3)
            p.drawPath(path)
            p.drawLine(QPointF(0, 12), QPointF(0, 20))


def big(text: str, size: float, color: str, height: int) -> QLabel:
    label = ztos._label(text, ztos.FONT_LIGHT, size, QColor(color))
    # the theme's own style would win over the font
    label.setStyleSheet(f"color: {color}; font-size: {size}px; font-family: 'Segoe UI Light', 'Selawik Light', "
                        "'Open Sans Light', 'Open Sans';")
    label.setMinimumHeight(height)
    label.setAlignment(Qt.AlignLeft | Qt.AlignTop)
    return label


class Listen(ztos.Page):
    """One set of phrases, one after the other, without a touch."""

    def __init__(self, key: str):
        self.key = key
        self.name, _, self.todo = phrases.SETS[key]
        super().__init__(self.name, scroll=False)
        self.count = self.text("getting ready...", 14, QColor(150, 150, 150))
        self.prompt = self.add(big("", 31, "#ffffff", 128))
        self.ring = self.add(Ring())
        self.heard = self.add(big("", 19, "#a0a0a0", 84))
        self.pause = ztos.RoundButton("pause", "pause", self.toggle)
        self.bar(ztos.RoundButton("refresh", "again", self.again), self.pause,
                 ztos.RoundButton("›", "skip", self.skip))
        said = results.of(key)["said"]
        self.index = next((i for i, n in enumerate(self.todo) if str(n) not in said), 0)
        if len(said) >= len(self.todo):
            results[key] = {"room": None, "said": {}}
        self.state, self.ears = "getting ready", None
        self.next = QTimer(self, singleShot=True)
        self.next.timeout.connect(self.ask)
        self.told = Told()
        self.told.said.connect(self.on_told)

    def shown(self):
        if self.ears is None and self.state != "finished":
            self.start()

    def start(self):
        self.state = "getting ready"
        told = self.told
        self.ears = ears.Ears(lambda kind, data: told.said.emit(kind, data), phrases.words())
        self.ears.start()

    def close_ears(self):
        self.next.stop()
        if self.ears:
            self.ears.stop()
            self.ears = None

    def back(self):
        self.close_ears()
        self.state = "finished"
        home.refresh()
        return False

    # ---- the buttons
    def rest(self, why: str = ""):
        """The microphone is let go of, not just ignored."""
        if self.state in ("finished", "paused"):
            return
        self.close_ears()
        self.state = "paused"
        self.ring.listen(False)
        self.pause.set_glyph("play")
        self.pause.set_label("go on")
        self.heard.setText(why or "Paused. The microphone is off.")

    def toggle(self):
        if self.state == "paused":
            self.pause.set_glyph("pause")
            self.pause.set_label("pause")
            self.start()
        else:
            self.rest()

    def again(self):
        if self.state in ("listening", "between"):
            if self.state == "between" and self.index and self.moved:
                self.index -= 1
            self.ask()

    def skip(self):
        if self.state in ("listening", "between"):
            if self.state == "listening":
                self.index += 1
            self.ask()

    # ---- what comes from the listening thread
    def on_told(self, kind, data):
        if self.state in ("paused", "finished"):
            return
        if kind == "level":
            self.ring.level(*data)
        elif kind == "ready":
            self.state = "room"
            self.count.setText("first, the room")
            self.prompt.setText("Say nothing for three seconds" if self.key != "music"
                                else "Start the music, and say nothing for three seconds")
            self.heard.setText("This is how the room sounds, to tell your voice from it.")
            QTimer.singleShot(1500 if self.key != "music" else 6000, self.measure)
        elif kind == "room":
            results.of(self.key)["room"] = data
            self.ask()
        elif kind == "partial" and self.state == "listening":
            self.heard.setText(data)
        elif kind == "nobody":
            self.rest("Nobody spoke, so the microphone is off. Tap go on when you are ready.")
        elif kind == "heard" and self.state == "listening":
            self.keep(data)
        elif kind == "failed":
            print("failed:", data, flush=True)
            self.rest("The phone can't listen: " + data)

    def measure(self):
        if self.state == "room" and self.ears:
            self.ears.room()

    def ask(self):
        self.next.stop()
        if self.index >= len(self.todo):
            self.finish()
            return
        self.state, self.moved = "listening", False
        said = phrases.SAY[self.todo[self.index]][0]
        self.count.setText(f"{self.index + 1} of {len(self.todo)}  -  say")
        self.prompt.setText(f"\u201c{said}\u201d")
        self.heard.setText("")
        self.ring.listen(True)
        self.ears.phrase()

    def keep(self, data):
        n = self.todo[self.index]
        said, keys = phrases.SAY[n]
        sound = data.pop("sound")
        ears.save(SOUNDS / f"{self.key}-{n:02}.wav", sound)
        old = results.of(self.key)["said"].get(str(n), {})
        free, ours = (phrases.understood(data[k], keys) for k in ("free", "ours"))
        results.of(self.key)["said"][str(n)] = {
            "phrase": said, **data, "free_ok": free, "ours_ok": ours,
            "free_wrong_words": phrases.errors(said, data["free"]),
            "ours_wrong_words": phrases.errors(said, data["ours"]),
            "words": len(phrases.plain(said).split()), "tries": old.get("tries", 0) + 1}
        results.save()
        good = ours
        self.ring.listen(False, "yes" if good else "no")
        self.heard.setText(data["ours"] or "(nothing made out)")
        ztos.haptic("tick" if good else "heavy")
        self.state, self.moved = "between", True
        self.index += 1
        self.next.start(1300)

    def finish(self):
        self.close_ears()
        self.state = "finished"
        home.refresh()
        ztos.haptic("click")
        app.replace(Done(self.key))


class Done(ztos.Page):
    def __init__(self, key: str):
        n, free, ours = results.score(key)
        super().__init__("thank you")
        self.add(big(f"{ours} of {n}", 54, "#ffffff", 74))
        self.text("commands were understood." if n else "nothing was said.", 17)
        said = [s for s in results.get(key, {}).get("said", {}).values()]
        missed = [s for s in said if not s["ours_ok"]]
        if missed:
            self.section("misheard")
            for s in missed:
                self.entry(s["phrase"], s["ours"] or "(nothing made out)")
        if said:
            self.section("in numbers")
            answer = sorted(s["answer_s"] for s in said)[len(said) // 2]
            over = sorted(s["voice_db"] - s["floor_db"] for s in said)[len(said) // 2]
            self.text(f"Listening for commands only: {ours} of {n}\nListening for any words: {free} of {n}\n"
                      f"Answer after your last word: {answer:.1f} s\nYour voice over the room: {over:.0f} dB", 14)
        self.bar(ztos.RoundButton("check", "done", app.pop))


class Home(ztos.Page):
    def __init__(self):
        super().__init__("say something")
        self.text("The phone will do things when you ask aloud: alarms, routes, music, searches. "
                  "Here you see what to say, and how well it hears you.", 16)
        self.text("Your voice stays on this phone. The microphone is on only during a test, and off when you pause or leave. "
                  "Nothing you say here is carried out yet.", 14, QColor(150, 150, 150))
        self.rows = {}
        for key, (name, detail, _) in phrases.SETS.items():
            if key == "near":
                self.section("the whole test")
            self.rows[key] = self.entry(name, detail, lambda k=key: self.go(k))
        self.section("your recordings")
        self.wipe = self.entry("delete my recordings", "", self.ask_wipe)
        self.refresh()

    def go(self, key):
        if not ears.MODEL.is_dir():
            ztos.message("The phone can't hear yet", "The speech model is not on this phone.", ["ok"], lambda i: None)
            return
        app.push(Listen(key))

    def refresh(self):
        for key, row in self.rows.items():
            _, detail, todo = phrases.SETS[key]
            n, _, ours = results.score(key)
            row.set_detail(detail if not n else f"{n} of {len(todo)} said, {ours} understood")
        n = len(list(SOUNDS.glob("*.wav")))
        self.wipe.set_detail(f"{n} kept on this phone" if n else "there are none")

    def ask_wipe(self):
        if any(SOUNDS.glob("*.wav")):
            ztos.message("Delete your recordings?", "The text and the scores stay.", ["delete", "cancel"],
                         lambda i: self.do_wipe() if i == 0 else None)

    def do_wipe(self):
        shutil.rmtree(SOUNDS, ignore_errors=True)
        self.refresh()


home = Home()


def left(state):
    """Another app is in front: let go of the microphone."""
    if state != Qt.ApplicationActive:
        for page in QApplication.allWidgets():
            if isinstance(page, Listen):
                page.rest("The microphone was turned off while you were away.")


QGuiApplication.instance().applicationStateChanged.connect(left)
app.run(home)
