"""A video on the whole screen, with its controls. libmpv decodes it and plays its
sound; the pictures come here as plain memory, and always from the processor: the
OnePlus 6's video chip has hung the whole phone."""

import ctypes
import os
import threading
import time
from ctypes import byref, c_char_p, c_int, c_int64, c_size_t, c_uint64, c_void_p

import ztos
from PySide6.QtCore import QPointF, QRectF, QSizeF, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter, QPen, QPolygonF, QTransform
from PySide6.QtWidgets import QWidget

import pixels
from common import tr

AWAY_MS, JUMP, SLOP = 3200, 10, 12


def clock(seconds) -> str:
    s = max(0, int(seconds or 0))
    return f"{s // 3600}:{s // 60 % 60:02}:{s % 60:02}" if s >= 3600 else f"{s // 60}:{s % 60:02}"


def held() -> int:
    """The edge of the phone that is up: 0 the top, 90 the right, 180, 270."""
    try:
        with open(os.path.join(os.environ.get("XDG_RUNTIME_DIR", ""), "ztos-orientation")) as f:
            n = int(f.read(8))
        return n if n in (0, 90, 180, 270) else 0
    except (OSError, ValueError):
        return 0


class _Param(ctypes.Structure):
    _fields_ = [("type", c_int), ("data", c_void_p)]


_WAKE = ctypes.CFUNCTYPE(None, c_void_p)
_lib = None


def _mpv():
    global _lib
    if _lib is None:
        m = ctypes.CDLL("libmpv.so.2")
        for name, result, args in (
                ("mpv_create", c_void_p, []),
                ("mpv_initialize", c_int, [c_void_p]),
                ("mpv_set_option_string", c_int, [c_void_p, c_char_p, c_char_p]),
                ("mpv_set_property_string", c_int, [c_void_p, c_char_p, c_char_p]),
                ("mpv_get_property_string", c_void_p, [c_void_p, c_char_p]),
                ("mpv_command_async", c_int, [c_void_p, c_uint64, ctypes.POINTER(c_char_p)]),
                ("mpv_free", None, [c_void_p]),
                ("mpv_terminate_destroy", None, [c_void_p]),
                ("mpv_render_context_create", c_int, [ctypes.POINTER(c_void_p), c_void_p, ctypes.POINTER(_Param)]),
                ("mpv_render_context_set_update_callback", None, [c_void_p, _WAKE, c_void_p]),
                ("mpv_render_context_update", c_uint64, [c_void_p]),
                ("mpv_render_context_render", c_int, [c_void_p, ctypes.POINTER(_Param)]),
                ("mpv_render_context_free", None, [c_void_p])):
            f = getattr(m, name)
            f.restype, f.argtypes = result, args
        _lib = m
    return _lib


class Film:
    """One video in libmpv. `came()` is called, on its own thread, for each new picture."""

    def __init__(self, path: str, came, options=()):
        self.m, self.came = _mpv(), came
        import locale
        locale.setlocale(locale.LC_NUMERIC, "C")        # libmpv will not start otherwise
        self.h = self.m.mpv_create()
        if not self.h:
            raise RuntimeError("mpv")
        for k, v in (("vo", "libmpv"), ("hwdec", "no"), ("vd-lavc-threads", "4"), ("config", "no"), ("terminal", "no"),
                     ("input-default-bindings", "no"), ("osc", "no"), ("osd-level", "0"), ("ytdl", "no"), ("load-scripts", "no"),
                     ("keep-open", "yes"), ("audio-client-name", "Gallery"), ("sub", "no"), ("hr-seek", "yes"),
                     # (zimg, the usual one, manages 10 of these pictures a second there)
                     ("profile", "sw-fast"), ("sws-allow-zimg", "no"), *options):
            self.m.mpv_set_option_string(self.h, k.encode(), v.encode())
        self.r = c_void_p()
        if self.m.mpv_initialize(self.h) < 0:
            self.m.mpv_terminate_destroy(self.h)
            raise RuntimeError("mpv")
        kind = ctypes.create_string_buffer(b"sw")
        want = (_Param * 2)(_Param(1, ctypes.cast(kind, c_void_p)), _Param(0, None))
        if self.m.mpv_render_context_create(byref(self.r), self.h, want) < 0:
            self.m.mpv_terminate_destroy(self.h)
            raise RuntimeError("mpv")
        self.lock, self.size = threading.Lock(), (0, 0)
        self.front, self.back = None, None      # (memory, w, h, stride)
        self.ended, self.anew = False, False
        self.news = threading.Event()
        self._wake = _WAKE(lambda _: self.news.set())
        self.m.mpv_render_context_set_update_callback(self.r, self._wake, None)
        self.thread = threading.Thread(target=self._draw, daemon=True)
        self.thread.start()
        self.do("loadfile", path)

    def do(self, *words):
        line = (c_char_p * (len(words) + 1))(*[str(w).encode() for w in words], None)
        self.m.mpv_command_async(self.h, 0, line)

    def set(self, name: str, value: str):
        self.m.mpv_set_property_string(self.h, name.encode(), value.encode())

    def get(self, name: str) -> str:
        p = self.m.mpv_get_property_string(self.h, name.encode())
        if not p:
            return ""
        try:
            return ctypes.string_at(p).decode(errors="replace")
        finally:
            self.m.mpv_free(p)

    def number(self, name: str) -> float:
        try:
            return float(self.get(name))
        except ValueError:
            return 0.0

    def fit(self, w: int, h: int):
        """The size to make the pictures, in pixels."""
        if (w, h) != self.size:
            self.size, self.anew = (w, h), True
            self.news.set()

    def _draw(self):
        while not self.ended:
            self.news.wait(1)
            if not self.news.is_set() or self.ended:
                continue
            self.news.clear()
            fresh = self.m.mpv_render_context_update(self.r) & 1
            (w, h), anew = self.size, self.anew
            if w < 2 or h < 2 or not (fresh or anew):
                continue
            self.anew = False
            stride = (w * 4 + 63) // 64 * 64
            b = self.back
            if b is None or b[1:] != (w, h, stride):
                raw = ctypes.create_string_buffer(stride * h + 64)
                b = self.back = (raw, w, h, stride)
            at = (ctypes.addressof(b[0]) + 63) // 64 * 64
            size, step, wait = (c_int * 2)(w, h), c_size_t(stride), c_int(0)
            form = ctypes.create_string_buffer(b"bgr0")
            asked = (_Param * 6)(_Param(17, ctypes.cast(size, c_void_p)), _Param(18, ctypes.cast(form, c_void_p)),
                                 _Param(19, ctypes.cast(byref(step), c_void_p)), _Param(20, at),
                                 _Param(12, ctypes.cast(byref(wait), c_void_p)), _Param(0, None))
            if self.m.mpv_render_context_render(self.r, asked) >= 0:
                pixels.opaque(at, stride // 4 * h)
                with self.lock:
                    self.front, self.back = self.back, self.front
                self.came()

    def close(self):
        if self.ended:
            return
        self.ended = True
        self.news.set()
        self.thread.join(3)
        self.m.mpv_render_context_set_update_callback(self.r, _WAKE(0), None)
        self.m.mpv_render_context_free(self.r)
        self.m.mpv_terminate_destroy(self.h)


class Player(QWidget):
    """Over everything, on its own black. It turns with the phone; its buttons too."""
    over = Signal()                 # the user is done with it
    turned = Signal(int)            # swiped: to the next, or the one before
    _came = Signal()

    def __init__(self, parent, path: str, size, poster=None, turn=None):
        super().__init__(parent)
        self.setAttribute(Qt.WA_OpaquePaintEvent)
        self.path, self.video, self.poster = path, QSizeF(size), poster
        self._turn = turn or held
        self.angle = 0
        self.at = self.long = 0.0
        self.paused = self.finished = self.mute = self.silent = False
        self.shown, self.scrub, self.down = True, None, None
        self.was_playing = False
        self.frames, self.failed = 0, False
        self._came.connect(self._picture, Qt.QueuedConnection)
        self.film = Film(path, self._came.emit)
        self._look = QTimer(self, interval=150)
        self._look.timeout.connect(self.look)
        self._look.start()
        self._hide = QTimer(self, singleShot=True, interval=AWAY_MS)
        self._hide.timeout.connect(self._away)
        self._hide.start()
        self.born = time.monotonic()
        QGuiApplication.instance().applicationStateChanged.connect(self._state)

    # where things are: in the viewer's own directions, whichever way the phone is held
    def _wide(self) -> bool:
        return self.angle % 180 != 0

    def room(self) -> QSizeF:
        return QSizeF(self.height(), self.width()) if self._wide() else QSizeF(self.width(), self.height())

    def turning(self) -> QTransform:
        """From those to the screen's."""
        t = QTransform()
        if self.angle == 90:            # the right edge is up
            t.translate(self.width(), 0)
        elif self.angle == 180:
            t.translate(self.width(), self.height())
        elif self.angle == 270:
            t.translate(0, self.height())
        t.rotate(self.angle)
        return t

    def frame(self) -> QRectF:
        room = self.room()
        s = self.video.scaled(room, Qt.KeepAspectRatio)
        r = QRectF(0, 0, s.width(), s.height())
        r.moveCenter(QPointF(room.width() / 2, room.height() / 2))
        return r

    def middle(self) -> QPointF:
        room = self.room()
        return QPointF(room.width() / 2, room.height() / 2)

    def bar(self) -> QRectF:
        room = self.room()
        return QRectF(24, room.height() - 58, room.width() - 48 - 52, 4)

    def resizeEvent(self, event):
        self._sized()

    def _state(self, state):
        """Another app is in front: it waits."""
        if state != Qt.ApplicationActive and self.frames and not self.film.ended:
            self.film.set("pause", "yes")

    def _sized(self):
        f, k = self.frame(), self.devicePixelRatioF()
        if self.width() > 20:
            self.film.fit(max(2, round(f.width() * k)), max(2, round(f.height() * k)))
        self.update()

    # what it is doing
    def look(self):
        turn = self._turn() if self.width() <= self.height() else 0     # the shell may turn the whole screen itself
        if turn != self.angle:
            self.angle = turn
            self.down = self.scrub = None
            self._sized()
        f = self.film
        self.at, self.long = f.number("time-pos"), f.number("duration") or self.long
        self.paused, self.finished = f.get("pause") == "yes", f.get("eof-reached") == "yes"
        self.silent = f.get("aid") in ("no", "")
        if not self.frames and not self.failed and time.monotonic() - self.born > 4 and f.get("idle-active") == "yes":
            self.failed = True
        if (self.paused or self.finished) and not self.shown:
            self.show_controls()
        if self.shown:
            self.update()

    def _picture(self):
        self.frames += 1
        self.update()

    def show_controls(self, on=True):
        self.shown = on
        if on:
            self._hide.start()
        self.update()

    def _away(self):
        if self.paused or self.finished or self.scrub is not None:
            self._hide.start()
        else:
            self.show_controls(False)

    def toggle(self):
        if self.finished:
            self.film.do("seek", 0, "absolute")
            self.film.set("pause", "no")
        else:
            self.film.set("pause", "no" if self.paused else "yes")
        self.paused = not self.paused
        self.finished = False
        ztos.haptic("click")
        self.show_controls()

    def jump(self, by: float):
        self.seek(self.at + by)
        ztos.haptic("tick")
        self.show_controls()

    def seek(self, to: float, rough=False):
        to = max(0.0, min(max(0.0, self.long - 0.05), to))
        self.at, self.finished = to, False
        self.film.do("seek", f"{to:.3f}", "absolute+keyframes" if rough else "absolute+exact")

    # the finger
    def _place(self, event) -> QPointF:
        return self.turning().inverted()[0].map(event.position())

    def mousePressEvent(self, event):
        at = self._place(event)
        self.down, self.moved = at, False
        b = self.bar()
        if self.shown and self.long and b.adjusted(-18, -24, 18, 24).contains(at):
            self.scrub, self.was_playing = self._along(at), not self.paused and not self.finished
            self.film.set("pause", "yes")
            self._sought = 0.0
            self.seek(self.scrub, rough=True)
            self.update()

    mouseDoubleClickEvent = mousePressEvent

    def _along(self, at) -> float:
        b = self.bar()
        return max(0.0, min(1.0, (at.x() - b.x()) / b.width())) * self.long

    def mouseMoveEvent(self, event):
        if self.down is None:
            return
        at = self._place(event)
        if self.scrub is not None:
            self.scrub = self._along(at)
            if time.monotonic() - self._sought > 0.12:
                self._sought = time.monotonic()
                self.seek(self.scrub, rough=True)
            self._hide.start()
            self.update()
        elif (at - self.down).manhattanLength() > SLOP:
            self.moved = True

    def mouseReleaseEvent(self, event):
        down, self.down = self.down, None
        if down is None:
            return
        at = self._place(event)
        if self.scrub is not None:
            to, self.scrub = self.scrub, None
            self.seek(to)
            if self.was_playing:
                self.film.set("pause", "no")
            ztos.haptic("tick")
            self.show_controls()
            return
        gone = at - down
        if self.moved:
            if abs(gone.x()) > 70 and abs(gone.x()) > 1.5 * abs(gone.y()):
                self.turned.emit(-1 if gone.x() > 0 else 1)
            return
        if not self.shown:
            self.show_controls()
            return
        c = self.middle()
        if (at - c).manhattanLength() < 56:
            self.toggle()
        elif abs(at.y() - c.y()) < 40 and 56 <= abs(at.x() - c.x()) < 140:
            self.jump(JUMP if at.x() > c.x() else -JUMP)
        elif at.x() < 64 and at.y() < 64:
            self.over.emit()
        elif self._sound().adjusted(-14, -14, 14, 14).contains(at) and not self.silent:
            self.mute = not self.mute
            self.film.set("mute", "yes" if self.mute else "no")
            ztos.haptic("tick")
            self.show_controls()
        elif not (self.paused or self.finished):
            self.show_controls(False)

    def _sound(self) -> QRectF:
        b = self.bar()
        return QRectF(b.right() + 26, b.center().y() - 11, 22, 22)

    def paintEvent(self, event):
        p = QPainter(self)
        p.fillRect(self.rect(), QColor("black"))
        p.setTransform(self.turning(), True)
        f = self.frame()
        with self.film.lock:
            if self.film.front:
                raw, w, h, stride = self.film.front
                skip = -ctypes.addressof(raw) % 64
                image = QImage(memoryview(raw)[skip:skip + stride * h], w, h, stride, QImage.Format_RGB32)
                if abs(w / h - f.width() / f.height()) < 0.02:      # (one from before a turn is another shape)
                    p.drawImage(f, image)
                del image
            elif self.poster is not None and not self.poster.isNull():
                p.drawImage(f, self.poster)
        if self.shown:
            self._controls(p)

    def _controls(self, p):
        room, c, b = self.room(), self.middle(), self.bar()
        p.setRenderHints(QPainter.Antialiasing | QPainter.TextAntialiasing)
        p.fillRect(QRectF(0, 0, room.width(), room.height()), QColor(0, 0, 0, 70))
        white = QColor("white")
        line = QPen(white, 2.4, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin)
        # back
        p.setPen(line)
        p.drawPolyline(QPolygonF([QPointF(35, 22), QPointF(25, 32), QPointF(35, 42)]))
        p.drawLine(QPointF(26, 32), QPointF(46, 32))
        if self.failed:
            p.setFont(ztos._font(ztos.FONT_REGULAR, 16))
            p.drawText(QRectF(0, 0, room.width(), room.height()), Qt.AlignCenter,
                       tr("This video cannot be played.", "Cette vidéo est illisible."))
            return
        # play, pause, again
        p.setBrush(QColor(0, 0, 0, 120))
        p.setPen(QPen(white, 2))
        p.drawEllipse(c, 34, 34)
        p.setPen(Qt.NoPen)
        p.setBrush(white)
        if self.finished:
            p.setBrush(Qt.NoBrush)
            p.setPen(QPen(white, 3, Qt.SolidLine, Qt.RoundCap))
            p.drawArc(QRectF(c.x() - 13, c.y() - 13, 26, 26), 60 * 16, 300 * 16)
            p.setPen(Qt.NoPen)
            p.setBrush(white)
            p.drawPolygon(QPolygonF([c + QPointF(4, -19), c + QPointF(15, -11), c + QPointF(3, -5)]))
        elif self.paused and self.scrub is None:
            p.drawPolygon(QPolygonF([c + QPointF(-9, -15), c + QPointF(17, 0), c + QPointF(-9, 15)]))
        else:
            p.drawRect(QRectF(c.x() - 11, c.y() - 14, 7, 28))
            p.drawRect(QRectF(c.x() + 4, c.y() - 14, 7, 28))
        # ten seconds either way
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
        for side in (-1, 1):
            q = c + QPointF(side * 96, 0)
            p.setPen(line)
            p.setBrush(Qt.NoBrush)
            p.drawArc(QRectF(q.x() - 17, q.y() - 17, 34, 34), (110 if side < 0 else 70) * 16, side * -300 * 16)
            tip = q + QPointF(side * 6, -16)
            p.drawPolyline(QPolygonF([tip + QPointF(-side * 6, -6), tip, tip + QPointF(-side * 6, 5)]))
            p.drawText(QRectF(q.x() - 17, q.y() - 17, 34, 34), Qt.AlignCenter, str(JUMP))
        # how far
        at = self.scrub if self.scrub is not None else self.at
        k = max(0.0, min(1.0, at / self.long)) if self.long else 0.0
        p.fillRect(b, QColor(255, 255, 255, 90))
        p.fillRect(QRectF(b.x(), b.y(), b.width() * k, b.height()), ztos.accent())
        p.setPen(Qt.NoPen)
        p.setBrush(white)
        p.drawEllipse(QPointF(b.x() + b.width() * k, b.center().y()), *((11, 11) if self.scrub is not None else (8, 8)))
        p.setPen(white)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 14))
        under = QRectF(b.x(), b.bottom() + 10, b.width(), 22)
        p.drawText(under, Qt.AlignLeft | Qt.AlignVCenter, clock(at))
        p.drawText(under, Qt.AlignRight | Qt.AlignVCenter, clock(self.long))
        # sound
        s = self._sound()
        p.setOpacity(0.4 if self.silent else 1)
        p.setPen(QPen(white, 1.8, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        p.setBrush(white)
        p.drawPolygon(QPolygonF([s.topLeft() + QPointF(x, y) for x, y in ((1, 8), (5, 8), (11, 3), (11, 19), (5, 14), (1, 14))]))
        p.setBrush(Qt.NoBrush)
        if self.mute or self.silent:
            p.drawLine(s.topLeft() + QPointF(15, 8), s.topLeft() + QPointF(21, 14))
            p.drawLine(s.topLeft() + QPointF(21, 8), s.topLeft() + QPointF(15, 14))
        else:
            p.drawArc(QRectF(s.x() + 9, s.y() + 6, 9, 10), -60 * 16, 120 * 16)
            p.drawArc(QRectF(s.x() + 7, s.y() + 2, 15, 18), -60 * 16, 120 * 16)

    def close_film(self):
        QGuiApplication.instance().applicationStateChanged.disconnect(self._state)
        self._look.stop()
        self._hide.stop()
        self.film.close()
