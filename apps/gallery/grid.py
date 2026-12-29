"""Photos side by side, with the month over them; hold one to choose several."""

import time

import ztos
from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QFontMetricsF, QPainter, QPen, QPolygonF
from PySide6.QtWidgets import QWidget

from brain import MONTHS
from common import FRENCH, counted, tr
from player import clock

ACROSS, GAP, HEAD = 4, 3, 40


def month(when: float) -> str:
    if not when:
        return tr("no date", "sans date")
    t = time.localtime(when)
    return f"{MONTHS[t.tm_mon - 1][FRENCH]} {t.tm_year}"


def film_mark(p, r, seconds: float):
    """On a video's small picture: that it plays, and how long."""
    font = ztos._font(ztos.FONT_SEMIBOLD, 12)
    text = clock(round(seconds)) if seconds else ""
    w = QFontMetricsF(font).horizontalAdvance(text) + (24 if text else 18)
    box = QRectF(r.right() - w - 4, r.bottom() - 22, w, 18)
    p.fillRect(box, QColor(0, 0, 0, 150))
    p.setPen(Qt.NoPen)
    p.setBrush(QColor("white"))
    x, y = box.x() + 6, box.center().y()
    p.drawPolygon(QPolygonF([QPointF(x, y - 5), QPointF(x + 8, y), QPointF(x, y + 5)]))
    p.setBrush(Qt.NoBrush)
    p.setPen(QColor("white"))
    p.setFont(font)
    p.drawText(box.adjusted(18, 0, 0, 0), Qt.AlignLeft | Qt.AlignVCenter, text)


class Grid(ztos._Pressable):
    opened = Signal(object)
    chosen = Signal()               # choosing began, ended, or changed

    def __init__(self, app, dated=True, choose=True, side=0):
        super().__init__()
        self.g, self.dated, self.choose = app, dated, choose
        self.side = side
        self.photos, self.rows, self.heads, self.at_key = [], [], [], {}
        self.picks: set = set()
        self.choosing = False
        self._at = None
        self._wait = QTimer(self, singleShot=True, interval=ztos.HOLD_MS)
        self._wait.timeout.connect(self._held)
        app.thumbed.connect(self._thumbed)

    def show_photos(self, photos: list):
        self.photos = list(photos)
        self.picks &= {p.path for p in photos}
        if self.choosing and not self.picks:
            self.stop_choosing()
        self._lay()

    def resizeEvent(self, event):
        super().resizeEvent(event)
        if event.size().width() != event.oldSize().width():
            self._lay()

    def _lay(self):
        w = self.width()
        across = max(ACROSS, round(w / 100))        # sideways more of them, not larger ones
        cell = (w - GAP * (across - 1)) / across
        self.rows, self.heads, self.at_key = [], [], {}
        y, i, now = 0.0, 0, None
        while i < len(self.photos):
            if self.dated:
                name = month(self.photos[i].when)
                if name != now:
                    y += 10 if self.heads else 0
                    self.heads.append((y, name))
                    now = name
                    y += HEAD
            n = i
            while n < len(self.photos) and n - i < across and (not self.dated or month(self.photos[n].when) == now):
                self.at_key[self.photos[n].key] = QRectF(self.side + (n - i) * (cell + GAP), y, cell, cell)
                n += 1
            self.rows.append((y, cell, i, n))
            y += cell + GAP
            i = n
        self.setFixedHeight(max(1, round(y)))
        self.content_changed()
        self.update()

    def _thumbed(self, key: str):
        r = self.at_key.get(key)
        if r is not None:
            self.update(r.toAlignedRect())

    def hit(self, pos):
        for p in self.photos:
            r = self.at_key.get(p.key)
            if r is not None and r.contains(pos):
                return p
        return None

    # the finger: tap opens (or chooses), a hold begins to choose
    def mousePressEvent(self, event):
        if event.button() == Qt.LeftButton:
            self._at = event.position()
            self._was_held = False
            if self.choose:
                self._wait.start()

    mouseDoubleClickEvent = mousePressEvent

    def cancel(self):
        self._at = None
        self._wait.stop()

    def mouseReleaseEvent(self, event):
        at, self._at = self._at, None
        self._wait.stop()
        if at is None or self._was_held:
            return
        photo = self.hit(at)
        if photo is None:
            return
        if self.choosing:
            self.toggle(photo)
        else:
            self.opened.emit(photo)

    def _held(self):
        photo = self.hit(self._at) if self._at is not None else None
        if photo is not None:
            self._was_held = True
            ztos.haptic("heavy")
            self.choosing = True
            self.toggle(photo, on=True)

    def toggle(self, photo, on=None):
        on = photo.path not in self.picks if on is None else on
        (self.picks.add if on else self.picks.discard)(photo.path)
        if not on or not self._was_held:
            ztos.haptic("tick")
        self.content_changed()
        self.update()
        self.chosen.emit()

    def start_choosing(self):
        self.choosing = True
        self.content_changed()
        self.update()
        self.chosen.emit()

    def stop_choosing(self):
        self.choosing = False
        self.picks.clear()
        self.content_changed()
        self.update()
        self.chosen.emit()

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHints(QPainter.Antialiasing | QPainter.TextAntialiasing | QPainter.SmoothPixmapTransform)
        top, bottom = event.rect().top(), event.rect().bottom()
        p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 20))
        p.setPen(QColor("white"))
        for y, name in self.heads:
            if y + HEAD >= top and y <= bottom:
                p.drawText(QRectF(ztos.MARGIN + self.side, y, self.width(), HEAD - 6), Qt.AlignLeft | Qt.AlignVCenter, name)
        for y, h, a, b in self.rows:
            if y + h < top or y > bottom:
                continue
            for photo in self.photos[a:b]:
                self._cell(p, self.at_key[photo.key], photo)

    def _cell(self, p, r, photo):
        image = self.g.thumb(photo)
        p.fillRect(r, QColor("#1f1f1f"))
        picked = photo.path in self.picks
        if image is not None and not image.isNull():
            if image.hasAlphaChannel():
                s = image.size().scaled(r.size().toSize() * 0.86, Qt.KeepAspectRatio)
                to = QRectF(0, 0, s.width(), s.height())
                to.moveCenter(r.center())
                p.drawImage(to, image)
            else:
                p.drawImage(r, image)
        elif image is not None:
            p.setPen(QPen(ztos.GREY, 2))
            c = r.center()
            p.drawLine(c + QPointF(-8, -8), c + QPointF(8, 8))
            p.drawLine(c + QPointF(8, -8), c + QPointF(-8, 8))
        if photo.film:
            film_mark(p, r, self.g.longs.get(photo.key, 0))
        if self.choosing:
            if picked:
                p.fillRect(r, QColor(0, 0, 0, 90))
                p.setPen(QPen(ztos.accent(), 4))
                p.drawRect(r.adjusted(2, 2, -2, -2))
            mark = QRectF(r.right() - 26, r.top() + 4, 22, 22)
            p.setPen(QPen(QColor("white"), 1.6))
            p.setBrush(ztos.accent() if picked else QColor(0, 0, 0, 110))
            p.drawRect(mark)
            p.setBrush(Qt.NoBrush)
            if picked:
                c = mark.center()
                p.setPen(QPen(QColor("white"), 2.4, Qt.SolidLine, Qt.RoundCap))
                p.drawPolyline([c + QPointF(-5, 0), c + QPointF(-1.5, 4), c + QPointF(6, -5)])
        elif self.g.lib.is_favourite(photo.path):
            p.setPen(QColor("white"))
            p.setFont(ztos._font(ztos.FONT_REGULAR, 13))
            p.drawText(r.adjusted(6, 0, 0, -3), Qt.AlignLeft | Qt.AlignBottom, "♥")


class Cover(ztos._Pressable):
    """An album: its newest picture, its name, how many."""

    def __init__(self, app, name: str, photos: list, on_tap, on_hold=None, glyph=""):
        super().__init__()
        self.g, self.name, self.photos, self.glyph = app, name, photos, glyph
        self.setFixedHeight(204)
        self.tapped.connect(on_tap)
        if on_hold:
            self.held.connect(on_hold)
        app.thumbed.connect(self._thumbed)

    def _thumbed(self, key):
        if self.photos and self.photos[0].key == key:
            self.redraw()

    def draw(self, p):
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        side = self.width()
        r = QRectF(0, 0, side, side)
        image = self.g.thumb(self.photos[0]) if self.photos else None
        p.fillRect(r, QColor("#1f1f1f"))
        if image is not None and not image.isNull():
            if image.hasAlphaChannel():
                s = image.size().scaled((r.size() * 0.8).toSize(), Qt.KeepAspectRatio)
                to = QRectF(0, 0, s.width(), s.height())
                to.moveCenter(r.center())
                p.drawImage(to, image)
            else:
                p.drawImage(r, image)
            if self.photos[0].film:
                film_mark(p, r, self.g.longs.get(self.photos[0].key, 0))
        elif self.glyph:
            from PySide6.QtCore import QByteArray
            from PySide6.QtSvg import QSvgRenderer
            QSvgRenderer(QByteArray(ztos.resource(self.glyph))).render(p, QRectF(side / 2 - 22, side / 2 - 22, 44, 44))
        font = ztos._font(ztos.FONT_REGULAR, 16)
        p.setFont(font)
        p.setPen(QColor("white"))
        name = QFontMetricsF(font).elidedText(self.name, Qt.ElideRight, side)
        p.drawText(QRectF(0, side + 4, side, 22), Qt.AlignLeft | Qt.AlignVCenter, name)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        p.setPen(ztos.GREY)
        p.drawText(QRectF(0, side + 24, side, 18), Qt.AlignLeft | Qt.AlignVCenter, counted(self.photos))


class Covers(QWidget):
    """Covers side by side: two, and more when the phone is held sideways."""
    SPACE, UNDER = 12, 46

    def __init__(self, covers: list):
        super().__init__()
        self.covers = covers
        for c in covers:
            c.setParent(self)
        self._lay(328)

    def resizeEvent(self, event):
        super().resizeEvent(event)
        if event.size().width() != event.oldSize().width():
            self._lay(event.size().width())

    def _lay(self, w: int):
        n = max(2, round(w / 170))
        side = (w - self.SPACE * (n - 1)) // n
        down = side + self.UNDER + 10
        for i, c in enumerate(self.covers):
            c.setFixedHeight(side + self.UNDER)
            c.setGeometry(i % n * (side + self.SPACE), i // n * down, side, side + self.UNDER)
        self.setFixedHeight(max(1, (len(self.covers) + n - 1) // n * down))
