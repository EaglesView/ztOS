"""One photo on the whole screen: swipe to the next, pinch or tap twice to come
closer, tap for the buttons, hold the subject to lift it out."""

import os
import sys
import time
from collections import OrderedDict

import ztos
from PySide6.QtCore import QEasingCurve, QEvent, QPointF, QRectF, QSize, QSizeF, Qt, QTimer, QVariantAnimation, Signal
from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter, QPen, QPolygonF
from PySide6.QtWidgets import QWidget

import library
import pixels
from common import tr
from player import clock

HOLD_MS, SLOP, BETWEEN, CLOSEST = 420, 9, 20, 6.0


def rimmed(image: QImage, rim: int) -> QImage:
    """With a white edge, as a sticker has. Only for showing: what is saved has none."""
    out = QImage(image.width() + 2 * rim, image.height() + 2 * rim, QImage.Format_ARGB32_Premultiplied)
    out.fill(Qt.transparent)
    white = QImage(image.size(), QImage.Format_ARGB32_Premultiplied)
    white.fill(Qt.white)
    p = QPainter(white)
    p.setCompositionMode(QPainter.CompositionMode_DestinationIn)
    p.drawImage(0, 0, image)
    p.end()
    p = QPainter(out)
    d = round(rim * 0.7)
    for x, y in ((rim, 0), (-rim, 0), (0, rim), (0, -rim), (d, d), (d, -d), (-d, d), (-d, -d)):
        p.drawImage(rim + x, rim + y, white)
    p.drawImage(rim, rim, image)
    p.end()
    return out


class Canvas(QWidget):
    turned = Signal(int)            # to the next (1) or the one before (-1)
    tapped = Signal()
    resting = Signal(object)        # a finger has come to rest on the photo (0..1)
    held = Signal(object)           # and stayed
    picked = Signal(object)         # tapped, while choosing what to cut out
    away = Signal()                 # tapped beside what was lifted
    closer = Signal()               # near enough to want the whole picture

    def __init__(self):
        super().__init__()
        self.setAttribute(Qt.WA_AcceptTouchEvents)
        self.setAttribute(Qt.WA_OpaquePaintEvent)
        self.base = self.full = self.before = self.after = QImage()
        self.zoom, self.pan, self.slide = 1.0, QPointF(), 0.0
        self.choosing = self.busy = self.locked = False
        self.film = False               # a video: a tap plays it, and there is nothing to lift
        self.lifted, self.from_rect, self.lift, self.offset = QImage(), QRectF(), 0.0, QPointF()
        self.mark = None
        self.points: dict = {}
        self.mode = ""
        self.last_tap = (0.0, QPointF())
        self.moved = False
        self._rest = QTimer(self, singleShot=True, interval=110)
        self._rest.timeout.connect(lambda: self._where(self.down) and self.resting.emit(self._where(self.down)))
        self._hold = QTimer(self, singleShot=True, interval=HOLD_MS)
        self._hold.timeout.connect(self._held)
        self._sharp = QTimer(self, singleShot=True, interval=140)
        self._sharp.timeout.connect(self.update)
        self._spin = QTimer(self, interval=33)
        self._spin.timeout.connect(self._turn_ring)
        self.angle = 0
        self.down = QPointF()
        self.anim = QVariantAnimation(self, startValue=0.0, endValue=1.0)
        self.anim.valueChanged.connect(self._step)
        self.anim.finished.connect(self._arrived)
        self.plan = self.then = None

    # what it shows
    def show_photo(self, base: QImage):
        self.drop()
        self.anim.stop()
        self.base, self.full = base, QImage()
        self.zoom, self.pan, self.slide = 1.0, QPointF(), 0.0
        self.update()

    def swap(self, base: QImage):
        """The same photo, better: nothing on the screen moves."""
        self.base = base
        self.update()

    def fit(self, image: QImage) -> QRectF:
        s = QSizeF(image.size()).scaled(QSizeF(self.size()), Qt.KeepAspectRatio)
        # a small picture is not blown up past twice its own size
        k = min(1.0, 2.0 * image.width() / max(1.0, s.width() * self.devicePixelRatioF())) if image.width() < 400 else 1.0
        r = QRectF(0, 0, s.width() * k, s.height() * k)
        r.moveCenter(QRectF(self.rect()).center())
        return r

    def frame(self) -> QRectF:
        r = self.fit(self.base)
        c = r.center() + self.pan
        out = QRectF(0, 0, r.width() * self.zoom, r.height() * self.zoom)
        out.moveCenter(c)
        return out

    def _where(self, pos):
        """That point of the screen as a point of the photo; None beside it."""
        if self.base.isNull():
            return None
        f = self.frame()
        if not f.contains(pos):
            return None
        return ((pos.x() - f.x()) / f.width(), (pos.y() - f.y()) / f.height())

    # lifting the subject
    def wait_at(self, point):
        self.busy = True
        f = self.frame()
        self.mark = QPointF(f.x() + point[0] * f.width(), f.y() + point[1] * f.height())
        self._spin.start()

    def wait_over(self):
        self.busy = False
        self._spin.stop()
        self.mark = None
        self.update()

    def raise_up(self, cut: QImage, rect: QRectF):
        """`rect`: where it was, 0..1 of the photo."""
        self.wait_over()
        self._stop()
        f, ratio = self.frame(), self.devicePixelRatioF()
        self.from_rect = QRectF(f.x() + rect.x() * f.width(), f.y() + rect.y() * f.height(),
                                rect.width() * f.width(), rect.height() * f.height())
        size = (self.from_rect.size() * ratio).toSize().expandedTo(QSize(1, 1))
        most = QSize(round(self.width() * ratio), round(self.height() * ratio))
        if size.width() > most.width() or size.height() > most.height():
            size = size.scaled(most, Qt.KeepAspectRatio)
        self.rim = max(2, round(2.2 * ratio))
        self.lifted = rimmed(cut.scaled(size, Qt.IgnoreAspectRatio, Qt.SmoothTransformation), self.rim)
        self.drawn = self.from_rect.width() / size.width()      # points for each of its pixels
        self.offset = QPointF()
        self._run(260, QEasingCurve.OutBack, lambda t: setattr(self, "lift", t))

    def drop(self):
        self.lifted, self.lift = QImage(), 0.0
        self._rest.stop()
        self._hold.stop()
        self.wait_over()

    def _lifted_rect(self) -> QRectF:
        k = self.drawn * (1 + 0.05 * self.lift)
        r = QRectF(0, 0, self.lifted.width() * k, self.lifted.height() * k)
        c = self.from_rect.center() + self.offset - QPointF(0, 10 * self.lift)
        r.moveCenter(QPointF(max(20, min(self.width() - 20, c.x())), max(20, min(self.height() - 100, c.y()))))
        return r

    # movement
    def _run(self, ms, curve, step, then=None):
        self.anim.stop()
        self.plan, self.then = step, then
        self.anim.setDuration(int(ztos._dur(ms)))
        self.anim.setEasingCurve(curve)
        self.anim.start()

    def _step(self, t):
        if self.plan:
            self.plan(t)
            self._moving()

    def _arrived(self):
        then, self.then = self.then, None
        if then:
            then()
        self.update()

    def _stop(self):
        self.anim.stop()
        self.then = None

    def _moving(self):
        self._sharp.start()
        self.update()

    def _bound(self, pan: QPointF, zoom: float) -> QPointF:
        r = self.fit(self.base)
        x = max(0.0, (r.width() * zoom - self.width()) / 2)
        y = max(0.0, (r.height() * zoom - self.height()) / 2)
        return QPointF(max(-x, min(x, pan.x())), max(-y, min(y, pan.y())))

    def _glide(self, zoom: float, pan: QPointF, ms=220):
        z0, p0, pan = self.zoom, QPointF(self.pan), self._bound(pan, zoom)

        def step(t):
            self.zoom, self.pan = z0 + (zoom - z0) * t, p0 + (pan - p0) * t
        if zoom > 1.2:
            self.closer.emit()
        self._run(ms, QEasingCurve.OutCubic, step)

    def _about(self, point: QPointF, zoom: float) -> QPointF:
        """The pan that keeps what is under `point` there at another zoom."""
        c = QRectF(self.rect()).center()
        return point - c - (point - c - self.pan) * (zoom / self.zoom)

    def _go(self, step: int):
        x0, x1 = self.slide, -step * (self.width() + BETWEEN)

        def arrived():
            self.turned.emit(step)
        self._run(max(110, 240 * abs(x1 - x0) / max(1, self.width())), QEasingCurve.OutCubic,
                  lambda t: setattr(self, "slide", x0 + (x1 - x0) * t), arrived)

    def _slide_back(self):
        x0 = self.slide
        self._run(200, QEasingCurve.OutCubic, lambda t: setattr(self, "slide", x0 * (1 - t)))

    # fingers: the phone's (several at once), or a mouse
    def event(self, event):
        kind = event.type()
        if kind in (QEvent.TouchBegin, QEvent.TouchUpdate, QEvent.TouchEnd, QEvent.TouchCancel):
            if ztos.App.current is not None and ztos.App.current.turning():
                event.accept()
                return True
            if kind == QEvent.TouchCancel:
                self.points.clear()
                self._hold.stop()
                self._rest.stop()
                self._settle()
                return True
            down = {p.id(): p.position() for p in event.points() if p.state() != p.State.Released}
            self._fingers(down, event.timestamp())
            event.accept()
            return True
        return super().event(event)

    def mousePressEvent(self, event):
        self._fingers({0: event.position()}, event.timestamp())

    mouseDoubleClickEvent = mousePressEvent

    def mouseMoveEvent(self, event):
        if self.points:
            self._fingers({0: event.position()}, event.timestamp())

    def mouseReleaseEvent(self, event):
        self._fingers({}, event.timestamp())

    def wheelEvent(self, event):
        z = max(1.0, min(CLOSEST, self.zoom * (1.15 if event.angleDelta().y() > 0 else 1 / 1.15)))
        self._glide(z, self._about(event.position(), z), 120)

    def _fingers(self, down: dict, ms: float):
        was, self.points = self.points, {k: QPointF(v) for k, v in down.items()}
        if not was and down:
            self._press(next(iter(down.values())), ms)
        elif was and not down:
            self._release(next(iter(was.values())), ms)
        elif len(down) >= 2:
            a, b = list(down.values())[:2]
            between, middle = max(20.0, (a - b).manhattanLength()), (a + b) / 2
            if self.mode != "pinch":
                self._hold.stop()
                self._rest.stop()
                self.moved = True
                if self.lifted.isNull() and not self.base.isNull() and not self.locked and not self.film:
                    self._stop()
                    self.slide = 0.0
                    self.mode, self.grab = "pinch", (between, middle, self.zoom, QPointF(self.pan))
            else:
                d0, m0, z0, p0 = self.grab
                z = max(0.7, min(CLOSEST, z0 * between / d0))
                c = QRectF(self.rect()).center()
                self.zoom, self.pan = z, middle - c - (m0 - c - p0) * (z / z0)
                if z > 1.2:
                    self.closer.emit()
                self._moving()
        elif down:
            pos = next(iter(down.values()))
            if self.mode == "pinch":        # one finger left of two: it drags on
                self.mode, self.down, self.start = "pan", pos, QPointF(self.pan)
            self._drag(pos, ms)

    def _press(self, pos, ms):
        self.down, self.moved, self.mode = QPointF(pos), False, ""
        self.trail = [(ms, pos)]
        if self.anim.state() == QVariantAnimation.Running and self.then is None and self.lifted.isNull():
            self._stop()
        self.start = QPointF(self.offset if not self.lifted.isNull() else self.pan)
        self.slide0 = self.slide
        if self.lifted.isNull() and not self.busy and not self.choosing and not self.film and self._where(pos):
            self._rest.start()
            self._hold.start()

    def _drag(self, pos, ms):
        delta = pos - self.down
        self.trail = [*self.trail[-5:], (ms, pos)]
        if not self.moved:
            if max(abs(delta.x()), abs(delta.y())) < SLOP:
                return
            self.moved = True
            self._hold.stop()
            self._rest.stop()
            if not self.lifted.isNull():
                self.mode = "carry"
            elif self.zoom > 1.01:
                self.mode = "pan"
            elif abs(delta.x()) > abs(delta.y()) and not self.choosing and not self.busy and self.then is None:
                self.mode = "slide"
            self.down, delta = QPointF(pos), QPointF()
        if self.mode == "carry":
            self.offset = self.start + delta
        elif self.mode == "pan":
            want = self.start + delta
            held = self._bound(want, self.zoom)
            self.pan = held + (want - held) * 0.3
        elif self.mode == "slide":
            x = self.slide0 + delta.x()
            none = (x > 0 and self.before is None) or (x < 0 and self.after is None)
            self.slide = x * 0.3 if none else x
        self._moving()

    def _speed(self, ms) -> QPointF:
        t, p = self.trail[0]
        end, q = self.trail[-1]
        return (q - p) / (end - t) if end > t and ms - end < 80 else QPointF()

    def _release(self, pos, ms):
        self._hold.stop()
        self._rest.stop()
        mode, self.mode = self.mode, ""
        if mode == "slide":
            v = self._speed(ms).x()
            step = -1 if self.slide > 0 else 1
            far = abs(self.slide) > self.width() * 0.4 or (abs(v) > 0.35 and (v > 0) == (self.slide > 0))
            there = self.before if step < 0 else self.after
            self._go(step) if far and there is not None else self._slide_back()
        elif mode in ("pan", "pinch"):
            v = self._speed(ms) if mode == "pan" else QPointF()
            self._settle(v * 160)
        elif not self.moved:
            self._tap(pos, ms)

    def _settle(self, on=QPointF()):
        if self.slide:
            self._slide_back()
        elif self.zoom < 1.02:
            self._glide(1.0, QPointF())
        else:
            self._glide(self.zoom, self.pan + on, 320)

    def _tap(self, pos, ms):
        if self.busy:
            return
        if not self.lifted.isNull():
            if not self._lifted_rect().contains(pos):
                self.away.emit()
            return
        if self.choosing:
            where = self._where(pos)
            if where:
                self.picked.emit(where)
            return
        if self.film:
            self.tapped.emit()
            return
        then, at = self.last_tap
        if ms - then < 320 and (pos - at).manhattanLength() < 40:
            self.last_tap = (0.0, QPointF())
            z = 1.0 if self.zoom > 1.05 else 2.6
            self._glide(z, self._about(pos, z) if z > 1 else QPointF())
        else:
            self.last_tap = (ms, QPointF(pos))
        self.tapped.emit()

    def _held(self):
        where = self._where(self.down)
        if where and self.points and not self.moved and not self.busy:
            self.moved = True       # letting go is not a tap any more
            self.held.emit(where)

    def _turn_ring(self):
        self.angle = (self.angle + 12) % 360
        if self.mark is not None:
            self.update(QRectF(self.mark.x() - 30, self.mark.y() - 30, 60, 60).toAlignedRect())

    def _still(self) -> bool:
        return not self.points and self.anim.state() != QVariantAnimation.Running and not self._sharp.isActive()

    def paintEvent(self, event):
        p = QPainter(self)
        p.fillRect(event.rect(), QColor("black"))
        if self.slide:
            w = self.width() + BETWEEN
            other, x = (self.before, self.slide - w) if self.slide > 0 else (self.after, self.slide + w)
            if other is not None and not other.isNull():
                r = self.fit(other)
                p.drawImage(r.translated(x, 0), other)
        if not self.base.isNull():
            f = self.frame().translated(self.slide, 0)
            still = self._still()
            image = self.full if still and self.zoom > 1.05 and not self.full.isNull() else self.base
            p.setRenderHint(QPainter.SmoothPixmapTransform, still)
            seen = f.intersected(QRectF(self.rect()))
            if not seen.isEmpty():
                kx, ky = image.width() / f.width(), image.height() / f.height()
                p.drawImage(seen, image, QRectF((seen.x() - f.x()) * kx, (seen.y() - f.y()) * ky, seen.width() * kx, seen.height() * ky))
        if self.film and not self.slide:
            c = QRectF(self.rect()).center()
            p.setRenderHint(QPainter.Antialiasing)
            p.setPen(QPen(QColor("white"), 2))
            p.setBrush(QColor(0, 0, 0, 120))
            p.drawEllipse(c, 34, 34)
            p.setPen(Qt.NoPen)
            p.setBrush(QColor("white"))
            p.drawPolygon(QPolygonF([c + QPointF(-9, -15), c + QPointF(17, 0), c + QPointF(-9, 15)]))
            p.setBrush(Qt.NoBrush)
        if not self.lifted.isNull():
            p.fillRect(self.rect(), QColor(0, 0, 0, int(170 * max(0.0, min(1.0, self.lift)))))
            p.setRenderHint(QPainter.SmoothPixmapTransform)
            p.drawImage(self._lifted_rect(), self.lifted)
        if self.mark is not None:
            p.setRenderHint(QPainter.Antialiasing)
            p.setPen(QPen(QColor(0, 0, 0, 110), 7))
            p.drawEllipse(self.mark, 21, 21)
            p.setPen(QPen(QColor("white"), 3, Qt.SolidLine, Qt.RoundCap))
            p.drawArc(QRectF(self.mark.x() - 21, self.mark.y() - 21, 42, 42), -self.angle * 16, 250 * 16)


class Note(QWidget):
    """A line over the photo, said once and gone."""

    def __init__(self, parent):
        super().__init__(parent)
        self.setAttribute(Qt.WA_TransparentForMouseEvents)
        self.text = ""
        self._gone = QTimer(self, singleShot=True)
        self._gone.timeout.connect(self.hide)
        self.hide()

    def say(self, text: str, ms: int = 2200):
        self.text = text
        self.setGeometry(0, 0, self.parent().width(), 56)
        self.show()
        self.raise_()
        self.update()
        self._gone.start(ms) if ms else self._gone.stop()

    def paintEvent(self, event):
        p = QPainter(self)
        p.fillRect(self.rect(), QColor(0, 0, 0, 190))
        p.setPen(QColor("white"))
        p.setFont(ztos._font(ztos.FONT_REGULAR, 16))
        p.drawText(self.rect().adjusted(ztos.MARGIN, 0, -ztos.MARGIN, 0), Qt.AlignVCenter | Qt.AlignLeft | Qt.TextWordWrap, self.text)


class Bar(ztos.AppBar):
    """An app bar whose buttons change with what is being done."""

    def __init__(self, parent=None):
        super().__init__(parent=parent)
        self.buttons: dict = {}

    def button(self, name: str, glyph: str, label: str, on_tap):
        if len(glyph) > 1 and glyph not in ztos._GLYPHS:
            glyph = f"glyphs/{glyph}.svg"
        self.buttons[name] = self.add(ztos.RoundButton(glyph, label, on_tap))
        self.buttons[name].hide()
        return self.buttons[name]

    def only(self, *names):
        for name, b in self.buttons.items():
            b.setVisible(name in names)


class Viewer(QWidget):
    USUAL = ("favourite", "edit", "delete", "more")

    def __init__(self, app, g, photos: list, photo, actions):
        super().__init__()
        self.setObjectName("ztosPage")
        self.setAttribute(Qt.WA_StyledBackground, True)
        self.app, self.g, self.actions = app, g, actions
        self.photos = list(photos)
        self.at = next((i for i, p in enumerate(self.photos) if p.path == photo.path), 0)
        self.bases: OrderedDict = OrderedDict()
        self.asked: set = set()
        self.job = 0                # counts cut-outs: an answer to an old one is not wanted
        self.cut = None
        self.across = False
        self.canvas = Canvas()
        self.canvas.setParent(self)
        self.bar = Bar(self)
        self.bar.button("favourite", "heart", tr("favourite", "favori"), self.favourite)
        self.bar.button("edit", "edit", tr("edit", "modifier"), self.edit)
        self.bar.button("delete", "delete", tr("delete", "supprimer"), self.delete)
        self.bar.button("more", "more", tr("more", "plus"), self.more)
        self.bar.button("sticker", "sticker", tr("save", "garder"), self.save_sticker)
        self.bar.button("copy", "copy", tr("copy", "copier"), self.copy_cut)
        self.bar.button("cancel", "cancel", tr("cancel", "annuler"), self.back)
        self.note = Note(self)
        c = self.canvas
        c.turned.connect(self.turn)
        self.player = None
        c.tapped.connect(self.tapped)
        c.resting.connect(self.think)
        c.held.connect(self.lift)
        c.picked.connect(self.lift)
        c.away.connect(self.put_down)
        c.closer.connect(self.whole)
        g.changed.connect(self.refresh)
        self._ahead = QTimer(self, singleShot=True, interval=900)
        self._ahead.timeout.connect(self.ahead)
        self.show_buttons()

    @property
    def photo(self):
        return self.photos[self.at]

    def show_buttons(self):
        if not self.canvas.lifted.isNull():
            self.bar.only("sticker", "copy", "cancel")
        elif self.canvas.choosing:
            self.bar.only("cancel")
        else:
            on = self.g.lib.is_favourite(self.photo.path)
            self.bar.buttons["favourite"].set_glyph("glyphs/heart-on.svg" if on else "glyphs/heart.svg")
            self.bar.buttons["favourite"].redraw()
            self.bar.only(*(n for n in self.USUAL if n != "edit" or not self.photo.film))

    # a video
    def tapped(self):
        if self.photo.film:
            self.play()
        else:
            self.bar.setVisible(not self.bar.isVisible())

    def play(self):
        if self.player is not None or self.canvas.base.isNull():
            return
        from player import Player
        try:
            self.player = Player(self, self.photo.path, self.canvas.base.size(), self.canvas.base)
        except (OSError, RuntimeError, AttributeError) as error:
            print("gallery:", error, file=sys.stderr, flush=True)
            self.note.say(tr("Videos need mpv, which is not here.", "Les vidéos demandent mpv, qui n'est pas là."))
            return
        self.player.over.connect(self.stop)
        self.player.turned.connect(self.swiped)
        self.player.setGeometry(self.rect())
        self.player.show()
        self.player.raise_()

    def stop(self):
        player, self.player = self.player, None
        if player is not None:
            player.hide()
            player.close_film()
            player.deleteLater()

    def swiped(self, step):
        if 0 <= self.at + step < len(self.photos):
            self.stop()
            self.turn(step)

    def resizeEvent(self, event):
        if self.player is not None:
            self.player.setGeometry(self.rect())
        self.canvas.setGeometry(self.rect())
        self.bar.setGeometry(0, self.height() - 80, self.width(), 80)
        across = self.width() > self.height()
        if across != self.across:       # sideways the photo has all of the screen, until a tap
            self.across = across
            self.bar.setVisible(not across or self.canvas.choosing or not self.canvas.lifted.isNull())
        self.bases.clear()
        self.asked.clear()
        self.present()

    def shown(self):
        self.g.warm()

    # the pictures: this one, and those on either side of it
    def box(self) -> QSize:
        k = self.devicePixelRatioF()
        return QSize(max(1, round(self.width() * k)), max(1, round(self.height() * k)))

    def base(self, i: int):
        """None beyond the ends; empty while it loads."""
        if not 0 <= i < len(self.photos):
            return None
        photo = self.photos[i]
        image = self.bases.get(photo.key)
        if image is None and photo.key not in self.asked:
            self.asked.add(photo.key)
            box = self.box()
            self.g.away(lambda: self._read(photo, box), lambda image, k=photo.key: self._got(k, image), 8 if i == self.at else 7)
        return image if image is not None else QImage()

    @staticmethod
    def _read(photo, box):
        image = library.load(photo.path, box)
        # a PNG is read whole whatever was asked
        if image.width() > box.width() or image.height() > box.height():
            image = image.scaled(box, Qt.KeepAspectRatio, Qt.SmoothTransformation)
        return image

    def _got(self, key, image):
        if isinstance(image, Exception):
            image = QImage()
        self.asked.discard(key)
        self.bases[key] = image
        while len(self.bases) > 7:
            self.bases.popitem(last=False)
        if key == self.photo.key:
            if image.isNull():
                self.note.say(tr("This video cannot be read." if self.photo.film else "This picture cannot be read.", "Cette vidéo est illisible." if self.photo.film else "Cette image est illisible."), 0)
            self.canvas.swap(image)
        self._sides()

    def _sides(self):
        self.canvas.before, self.canvas.after = self.base(self.at - 1), self.base(self.at + 1)

    def present(self):
        if self.width() < 10 or not self.photos:
            return
        if self.player is not None and self.player.path != self.photo.path:
            self.stop()
        self.canvas.film = self.photo.film
        self.cut = None
        self.job += 1
        self.canvas.choosing = False
        self.note.hide()
        self.canvas.show_photo(self.base(self.at))
        self._sides()
        self.show_buttons()
        self._ahead.start()

    def turn(self, step: int):
        self.at = max(0, min(len(self.photos) - 1, self.at + step))
        self.present()

    def refresh(self):
        """The library changed under it."""
        here = self.photo.path
        kept = [self.g.lib.by_path[p.path] for p in self.photos if p.path in self.g.lib.by_path]
        if not kept:
            self.stop()
            QTimer.singleShot(0, lambda: self.app.page is self and self.app.pop())
            return
        same = here in self.g.lib.by_path
        old_key = self.photo.key
        self.photos = kept
        self.at = next((i for i, p in enumerate(kept) if p.path == here), min(self.at, len(kept) - 1))
        if same and self.photo.key == old_key:
            self._sides()
            self.show_buttons()
        else:
            self.present()

    def whole(self):
        """All of its pixels, once it is looked at closely."""
        key = self.photo.key
        if not self.canvas.full.isNull() or ("full", key) in self.asked or self.canvas.base.isNull():
            return
        self.asked.add(("full", key))

        def got(image, path=self.photo.path):
            self.asked.discard(("full", key))
            if not isinstance(image, Exception) and key == self.photo.key:
                self.canvas.full = image
                self.canvas.update()
        path = self.photo.path
        self.g.away(lambda: library.load(path), got, 8)

    # the subject
    def think(self, where):
        """A finger is resting on it: begin now, not when it has been held."""
        if not self.canvas.base.isNull() and not self.canvas.choosing:
            self.g.mask(self.photo, self.canvas.base, lambda _: None, self._wanted())
            self.whole()

    def ahead(self):
        """Plugged in, the outline is found before anyone asks: then lifting is
        at once. On the battery it is not worth the charge."""
        if self.app.page is self and not self.photo.film and not self.canvas.base.isNull() and ztos.battery().get("charging"):
            self.g.mask(self.photo, self.canvas.base, lambda _: None, self._wanted())

    def _wanted(self):
        key = self.photo.key
        return lambda: self.photo.key == key

    def lift(self, where):
        photo, canvas = self.photo, self.canvas
        if canvas.base.isNull():
            return
        ztos.haptic("tick")
        self.job += 1
        job = self.job
        canvas.wait_at(where)

        def masked(mask):
            if job != self.job:
                return
            if not mask:
                self.nothing(where)
                return
            image, path = canvas.full, photo.path

            def cut():
                return pixels.cut_out(library.load(path) if image.isNull() else image, mask, *where), None
            self.g.away(cut, done, 8)

        def done(answer):
            if job != self.job:
                return
            cut = None if isinstance(answer, Exception) else answer[0]
            if cut is None:
                self.nothing(where)
                return
            self.cut, rect = cut
            whole = self._size(photo)
            ztos.haptic("heavy")
            self.note.hide()
            canvas.raise_up(self.cut, QRectF(rect.x() / whole.width(), rect.y() / whole.height(),
                                             rect.width() / whole.width(), rect.height() / whole.height()))
            self.bar.show()
            self.show_buttons()
        self.g.mask(photo, canvas.base, masked, self._wanted())

    def _size(self, photo) -> QSize:
        """The picture's size as load() gives it."""
        if not self.canvas.full.isNull():
            return self.canvas.full.size()
        from PySide6.QtGui import QImageReader
        reader = QImageReader(library.Films.of(photo.path)[0] if photo.film else photo.path)
        reader.setAutoTransform(True)
        reader.setDecideFormatFromContent(True)
        size = reader.size()
        if size.width() * size.height() > library.MOST:
            k = (library.MOST / (size.width() * size.height())) ** 0.5
            size = QSize(max(1, int(size.width() * k)), max(1, int(size.height() * k)))
        return size.transposed() if library.on_its_side(reader) else size

    def nothing(self, where):
        self.canvas.wait_over()
        self.note.say(tr("Nothing stands out there.", "Rien ne se détache ici."))

    def put_down(self):
        self.job += 1
        self.cut = None
        self.canvas.choosing = False
        self.canvas.drop()
        self.note.hide()
        self.canvas.update()
        self.show_buttons()

    def remove_background(self):
        self.canvas.choosing = True
        self.canvas._glide(1.0, QPointF())
        self.bar.show()
        self.show_buttons()
        self.note.say(tr("Tap what to keep.", "Touchez ce qu'il faut garder."), 0)
        self.g.mask(self.photo, self.canvas.base, lambda _: None, self._wanted())
        self.whole()

    def save_sticker(self):
        cut, path = self.cut, self.photo.path
        if cut is None:
            return
        self.put_down()

        def saved(new):
            self.note.say(tr("Saved with your stickers.", "Ajouté à vos autocollants.") if not isinstance(new, Exception)
                          else tr("It could not be saved.", "L'enregistrement a échoué."))
            self.g.scan()
        self.g.away(lambda: library.save_copy(cut, path, self.g.lib.stickers, "sticker"), saved, 8)

    def copy_cut(self):
        if self.cut is not None:
            QGuiApplication.clipboard().setImage(self.cut)
            self.put_down()
            self.note.say(tr("Copied.", "Copié."))

    # the buttons
    def favourite(self):
        on = not self.g.lib.is_favourite(self.photo.path)
        self.g.lib.favour([self.photo.path], on)
        ztos.haptic("click")
        self.g.changed.emit()

    def edit(self):
        if self.canvas.base.isNull():
            return
        from editor import Editor

        def saved(path):
            photo = self.g.lib.by_path.get(path)
            if photo is not None:
                self.photos.insert(self.at, photo)
                self.present()
                self.note.say(tr("Saved as a copy.", "Enregistré en copie."))
        self.app.push(Editor(self.app, self.g, self.photo, self.canvas.base, saved))

    def delete(self):
        self.actions.delete([self.photo.path])

    def more(self):
        ztos.menu(self.bar.buttons["more"], [
            (tr("play", "lire"), self.play) if self.photo.film else
            (tr("remove background", "enlever l'arrière-plan"), self.remove_background),
            (tr("add to an album", "ajouter à un album"), lambda: self.actions.add_to_album([self.photo.path])),
            *(() if self.photo.film else ((tr("copy", "copier"), self.copy),)),
            (tr("details", "détails"), self.details)])

    def copy(self):
        if self.canvas.base.isNull():
            return
        path = self.photo.path

        def got(image):
            if not isinstance(image, Exception) and not image.isNull():
                QGuiApplication.clipboard().setImage(image)
                self.note.say(tr("Copied.", "Copié."))
        self.g.away(lambda: library.load(path), got, 8)

    def details(self):
        photo, size = self.photo, self._size(self.photo)
        when = time.strftime("%Y-%m-%d  %H:%M", time.localtime(photo.when)) if photo.when else tr("no date", "sans date")
        weight = f"{photo.size / 1e6:.1f} MB" if photo.size > 1e5 else f"{photo.size / 1e3:.0f} kB"
        folder = os.path.relpath(os.path.dirname(photo.path), self.g.home)
        inside = [n for n, ps in self.g.lib.albums().items() if any(p.path == photo.path for p in ps)]
        text = f"{when}\n{size.width()} × {size.height()},  {weight}\n{folder}"
        if photo.film:
            text = text.replace("\n", f"\n{clock(round(library.Films.long(photo)))},  ", 1)
        if inside:
            text += "\n" + tr("In: ", "Dans : ") + ", ".join(inside)
        ztos.message(os.path.basename(photo.path), text)

    def back(self) -> bool:
        if self.player is not None:
            self.stop()
            return True
        if not self.canvas.lifted.isNull() or self.canvas.choosing or self.canvas.busy:
            self.put_down()
            return True
        if self.canvas.zoom > 1.05:
            self.canvas._glide(1.0, QPointF())
            return True
        return False
