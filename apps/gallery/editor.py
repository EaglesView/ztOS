"""Changing a photo: its light and colour, a look, the frame. It works on a copy
the size of the screen, and does it again on the whole picture to save: beside
the original, which is never touched."""

import ztos
from PySide6.QtCore import QPointF, QRectF, Qt, Signal
from PySide6.QtGui import QColor, QImage, QPainter, QPen, QTransform
from PySide6.QtWidgets import QGridLayout, QHBoxLayout, QStackedWidget, QVBoxLayout, QWidget

import library
import pixels
from common import tr
from viewer import Bar

# light, contrast, colour, warmth
LOOKS = [
    (("none", "aucun"), (0, 0, 0, 0)), (("vivid", "vif"), (.05, .2, .4, .05)), (("warm", "chaud"), (.05, .05, .1, .5)),
    (("cool", "froid"), (.02, .08, .0, -.5)), (("faded", "délavé"), (.18, -.3, -.3, .12)),
    (("black & white", "noir et blanc"), (.0, .12, -1, 0)), (("stark", "contrasté"), (-.05, .55, -1, 0)),
]
SHAPES = [(("free", "libre"), None), (("square", "carré"), 1.0), (("4:3",) * 2, 4 / 3), (("16:9",) * 2, 16 / 9)]


class Change:
    """All that was done to the picture, in the order it is applied: turned, then
    cropped (0..1 of the turned picture), then its light."""

    def __init__(self):
        self.quarter, self.mirrored = 0, False
        self.crop = QRectF(0, 0, 1, 1)
        self.light = [0.0, 0.0, 0.0, 0.0]

    def anything(self) -> bool:
        return bool(self.quarter or self.mirrored or self.crop != QRectF(0, 0, 1, 1) or any(self.light))

    def turned(self, image: QImage) -> QImage:
        if not self.quarter and not self.mirrored:
            return image
        t = QTransform()
        t.rotate(90 * self.quarter)
        if self.mirrored:
            t = t * QTransform.fromScale(-1, 1)
        return image.transformed(t)

    def framed(self, image: QImage) -> QImage:
        c = self.crop
        if c == QRectF(0, 0, 1, 1):
            return image
        w, h = image.width(), image.height()
        x, y = round(c.x() * w), round(c.y() * h)
        return image.copy(x, y, max(1, min(w - x, round(c.width() * w))), max(1, min(h - y, round(c.height() * h))))

    def apply(self, image: QImage) -> QImage:
        return pixels.adjusted(self.framed(self.turned(image)), *self.light)

    def rotate(self):
        self.quarter = (self.quarter + (3 if self.mirrored else 1)) % 4
        c = self.crop
        self.crop = QRectF(1 - c.y() - c.height(), c.x(), c.height(), c.width())

    def mirror(self):
        self.mirrored = not self.mirrored
        c = self.crop
        self.crop = QRectF(1 - c.x() - c.width(), c.y(), c.width(), c.height())


class Board(QWidget):
    """The picture as it will be; while framing, all of it, with the frame on it."""
    framed = Signal()

    def __init__(self):
        super().__init__()
        self.image = QImage()
        self.crop = None            # the frame being moved, or None
        self.shape = None
        self.grab = None

    def area(self) -> QRectF:
        s = self.image.size().scaled(self.width() - 32, self.height() - 32, Qt.KeepAspectRatio)
        r = QRectF(0, 0, s.width(), s.height())
        r.moveCenter(QRectF(self.rect()).center())
        return r

    def frame(self) -> QRectF:
        a, c = self.area(), self.crop
        return QRectF(a.x() + c.x() * a.width(), a.y() + c.y() * a.height(), c.width() * a.width(), c.height() * a.height())

    def set_shape(self, shape):
        """The largest frame of that shape round the middle of this one."""
        self.shape = shape
        if shape is None or self.image.isNull():
            return
        a, f = self.area(), self.frame()
        if self.image.height() > self.image.width():
            shape = 1 / shape
        self.shape = shape
        w = min(a.width(), a.height() * shape)
        h = w / shape
        x = max(a.x(), min(a.right() - w, f.center().x() - w / 2))
        y = max(a.y(), min(a.bottom() - h, f.center().y() - h / 2))
        self._take(QRectF(x, y, w, h))

    def _take(self, r: QRectF):
        a = self.area()
        self.crop = QRectF((r.x() - a.x()) / a.width(), (r.y() - a.y()) / a.height(), r.width() / a.width(), r.height() / a.height())
        self.framed.emit()
        self.update()

    def mousePressEvent(self, event):
        if self.crop is None:
            return
        f, p = self.frame(), event.position()
        near = lambda a, b: abs(a - b) < 28
        sides = ("l" if near(p.x(), f.left()) else "r" if near(p.x(), f.right()) else "",
                 "t" if near(p.y(), f.top()) else "b" if near(p.y(), f.bottom()) else "")
        inside = f.adjusted(-28, -28, 28, 28).contains(p)
        self.grab = (sides, p, f) if inside else None

    def mouseMoveEvent(self, event):
        if self.grab is None:
            return
        (sx, sy), p, f = self.grab
        d, a, least = event.position() - p, self.area(), 40.0
        r = QRectF(f)
        if not sx and not sy:
            r.translate(max(a.left() - f.left(), min(a.right() - f.right(), d.x())),
                        max(a.top() - f.top(), min(a.bottom() - f.bottom(), d.y())))
            self._take(r)
            return
        if sx == "l":
            r.setLeft(max(a.left(), min(f.right() - least, f.left() + d.x())))
        elif sx == "r":
            r.setRight(min(a.right(), max(f.left() + least, f.right() + d.x())))
        if sy == "t":
            r.setTop(max(a.top(), min(f.bottom() - least, f.top() + d.y())))
        elif sy == "b":
            r.setBottom(min(a.bottom(), max(f.top() + least, f.bottom() + d.y())))
        if self.shape:
            # the corner across from the finger stays where it is
            w = r.width() if sx else r.height() * self.shape
            most_w = (f.right() - a.left()) if sx == "l" else (a.right() - f.left())
            most_h = (f.bottom() - a.top()) if sy == "t" else (a.bottom() - f.top())
            w = max(least, min(w, most_w, most_h * self.shape))
            h = w / self.shape
            r = QRectF(f.right() - w if sx == "l" else f.left(), f.bottom() - h if sy == "t" else f.top(), w, h)
        self._take(r)

    def mouseReleaseEvent(self, event):
        self.grab = None

    def paintEvent(self, event):
        p = QPainter(self)
        p.fillRect(self.rect(), QColor("black"))
        if self.image.isNull():
            return
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        a = self.area()
        p.drawImage(a, self.image)
        if self.crop is None:
            return
        f = self.frame()
        shade = QColor(0, 0, 0, 160)
        for r in (QRectF(a.left(), a.top(), a.width(), f.top() - a.top()), QRectF(a.left(), f.bottom(), a.width(), a.bottom() - f.bottom()),
                  QRectF(a.left(), f.top(), f.left() - a.left(), f.height()), QRectF(f.right(), f.top(), a.right() - f.right(), f.height())):
            p.fillRect(r, shade)
        p.setPen(QPen(QColor(255, 255, 255, 110), 1))
        for i in (1, 2):
            p.drawLine(QPointF(f.left() + f.width() * i / 3, f.top()), QPointF(f.left() + f.width() * i / 3, f.bottom()))
            p.drawLine(QPointF(f.left(), f.top() + f.height() * i / 3), QPointF(f.right(), f.top() + f.height() * i / 3))
        p.setPen(QPen(QColor("white"), 1.5))
        p.drawRect(f)
        p.setPen(QPen(QColor("white"), 5))
        for x, dx in ((f.left(), 18), (f.right(), -18)):
            for y, dy in ((f.top(), 18), (f.bottom(), -18)):
                p.drawLine(QPointF(x, y), QPointF(x + dx, y))
                p.drawLine(QPointF(x, y), QPointF(x, y + dy))


class Chips(QWidget):
    """Words side by side, one of them lit; more than fit are dragged along."""
    chosen = Signal(int)

    def __init__(self, names: list, pictures=False):
        super().__init__()
        self.names, self.at, self.x, self.pictures = names, 0, 0.0, pictures
        self.icons: list = []
        self.press = None
        self.setFixedHeight(104 if pictures else 40)

    def _boxes(self) -> list:
        from PySide6.QtGui import QFontMetricsF
        fm, out, x = QFontMetricsF(ztos._font(ztos.FONT_REGULAR, 16)), [], ztos.MARGIN - self.x
        for name in self.names:
            w = 76.0 if self.pictures else fm.horizontalAdvance(name)
            out.append(QRectF(x, 0, w, self.height()))
            x += w + (10 if self.pictures else 24)
        self.length = x + self.x - 10
        return out

    def mousePressEvent(self, event):
        self.press = (event.position().x(), self.x, False)

    def mouseMoveEvent(self, event):
        if self.press:
            x0, was, moved = self.press
            dx = event.position().x() - x0
            if moved or abs(dx) > 9:
                self._boxes()
                self.press = (x0, was, True)
                self.x = max(0.0, min(max(0.0, self.length - self.width() + ztos.MARGIN), was - dx))
                self.update()

    def mouseReleaseEvent(self, event):
        press, self.press = self.press, None
        if press and not press[2]:
            for i, r in enumerate(self._boxes()):
                if r.adjusted(-10, 0, 10, 0).contains(event.position()):
                    self.at = i
                    ztos.haptic("tick")
                    self.update()
                    self.chosen.emit(i)
                    return

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHints(QPainter.Antialiasing | QPainter.TextAntialiasing | QPainter.SmoothPixmapTransform)
        for i, r in enumerate(self._boxes()):
            on = i == self.at
            p.setPen(ztos.accent() if on and not self.pictures else QColor("white") if on else ztos.GREY)
            if self.pictures:
                if i < len(self.icons):
                    p.drawImage(QRectF(r.x(), 2, 76, 76), self.icons[i])
                if on:
                    p.setPen(QPen(ztos.accent(), 3))
                    p.drawRect(QRectF(r.x() + 1.5, 3.5, 73, 73))
                    p.setPen(QColor("white"))
                p.setFont(ztos._font(ztos.FONT_REGULAR, 11.5))
                p.drawText(QRectF(r.x() - 5, 82, 86, 18), Qt.AlignHCenter, self.names[i])
            else:
                p.setFont(ztos._font(ztos.FONT_REGULAR, 16))
                p.drawText(r, Qt.AlignCenter, self.names[i])


class Editor(QWidget):
    def __init__(self, app, g, photo, base: QImage, on_saved):
        super().__init__()
        self.setObjectName("ztosPage")
        self.setAttribute(Qt.WA_StyledBackground, True)
        self.app, self.g, self.photo, self.on_saved = app, g, photo, on_saved
        most = 1000
        self.base = base if max(base.width(), base.height()) <= most else \
            base.scaled(most, most, Qt.KeepAspectRatio, Qt.SmoothTransformation)
        self.change = Change()
        self.saving = False
        self.across = None
        self.outer = QGridLayout(self)
        self.outer.setContentsMargins(0, 0, 0, 0)
        self.outer.setSpacing(0)
        self.board = Board()
        self.board.framed.connect(lambda: setattr(self.change, "crop", QRectF(self.board.crop)))
        self.panel = QStackedWidget()
        self.panel.setFixedHeight(132)

        # light: four sliders, one at a time, and one that sets the first two
        light = QWidget()
        box = QVBoxLayout(light)
        box.setContentsMargins(0, 4, 0, 4)
        self.kinds = Chips([tr("light", "lumière"), tr("contrast", "contraste"), tr("colour", "couleur"), tr("warmth", "chaleur")])
        self.kinds.chosen.connect(self._kind)
        box.addWidget(self.kinds)
        row = QHBoxLayout()
        row.setContentsMargins(ztos.MARGIN, 0, 4, 0)
        self.slider = ztos.Slider(self.kinds.names[0], 0, self._slide, -100, 100, "")
        row.addWidget(self.slider, 1)
        row.addWidget(ztos.RoundButton("glyphs/auto.svg", "auto", self.auto))
        box.addLayout(row)
        self.panel.addWidget(light)

        self.looks = Chips([tr(*n) for n, _ in LOOKS], pictures=True)
        self.looks.chosen.connect(self._look)
        self.panel.addWidget(self._centred(self.looks))

        crop = QWidget()
        box = QVBoxLayout(crop)
        box.setContentsMargins(0, 4, 0, 4)
        self.shapes = Chips([tr(*n) for n, _ in SHAPES])
        self.shapes.chosen.connect(lambda i: self.board.set_shape(SHAPES[i][1]))
        box.addWidget(self.shapes)
        row = QHBoxLayout()
        row.addStretch(1)
        row.addWidget(ztos.RoundButton("glyphs/rotate.svg", tr("rotate", "pivoter"), self.rotate))
        row.addWidget(ztos.RoundButton("glyphs/mirror.svg", tr("mirror", "miroir"), self.mirror))
        row.addStretch(1)
        box.addLayout(row)
        self.panel.addWidget(crop)

        self.bar = Bar()
        self.bar.button("light", "light", tr("light", "lumière"), lambda: self.go(0))
        self.bar.button("looks", "looks", tr("looks", "effets"), lambda: self.go(1))
        self.bar.button("crop", "crop", tr("crop", "rogner"), lambda: self.go(2))
        self.bar.button("save", "save", tr("save", "enregistrer"), self.save)
        self.bar.only("light", "looks", "crop", "save")
        self._place(False)
        self.go(0)

    def _place(self, across: bool):
        """The tools are under the photo, or beside it when the phone is held sideways."""
        self.across, grid = across, self.outer
        for w in (self.board, self.panel, self.bar):
            grid.removeWidget(w)
        grid.addWidget(self.board, 0, 0, 3 if across else 1, 1)
        grid.addWidget(self.panel, 1, 1 if across else 0)
        grid.addWidget(self.bar, 2, 1 if across else 0)
        grid.setRowStretch(0, 1)
        grid.setColumnStretch(0, 1)
        for w in (self.panel, self.bar):
            w.setMinimumWidth(330 if across else 0)
            w.setMaximumWidth(330 if across else 16777215)

    def resizeEvent(self, event):
        across = self.width() > self.height()
        if across != self.across:
            self._place(across)
        super().resizeEvent(event)

    @staticmethod
    def _centred(widget):
        w = QWidget()
        box = QVBoxLayout(w)
        box.setContentsMargins(0, 0, 0, 0)
        box.addStretch(1)
        box.addWidget(widget)
        box.addStretch(1)
        return w

    def go(self, tab: int):
        self.panel.setCurrentIndex(tab)
        self.board.crop = QRectF(self.change.crop) if tab == 2 else None
        if tab == 1:
            small = self.change.framed(self.change.turned(self.base)).scaled(228, 228, Qt.KeepAspectRatioByExpanding, Qt.SmoothTransformation)
            x, y = (small.width() - 228) // 2, (small.height() - 228) // 2
            small = small.copy(x, y, 228, 228).convertToFormat(self.base.format())
            self.looks.icons = [pixels.adjusted(small, *v) for _, v in LOOKS]
            self.looks.at = next((i for i, (_, v) in enumerate(LOOKS) if list(v) == self.change.light), -1)
            self.looks.update()
        elif tab == 0:
            self._kind(self.kinds.at)
        self.show_it()

    def show_it(self):
        image = self.change.turned(self.base)
        if self.board.crop is None:
            image = self.change.framed(image)
        self.board.image = pixels.adjusted(image, *self.change.light)
        self.board.update()

    def _kind(self, i):
        self.slider._caption = self.kinds.names[i]
        self.slider.set_value(round(self.change.light[i] * 100))

    def _slide(self, value):
        # the middle holds: "as it was" is easy to find again
        self.change.light[self.kinds.at] = 0.0 if abs(value) < 4 else value / 100
        self.show_it()

    def auto(self):
        light, contrast = pixels.suggestion(self.change.framed(self.change.turned(self.base)))
        self.change.light[0], self.change.light[1] = round(light, 2), round(contrast, 2)
        ztos.haptic("click")
        self._kind(self.kinds.at)
        self.show_it()

    def _look(self, i):
        self.change.light = list(LOOKS[i][1])
        self.show_it()

    def _turned(self):
        self.board.crop = QRectF(self.change.crop)
        if self.board.shape:
            self.board.shape = 1 / self.board.shape if self._quarter else self.board.shape
        self.show_it()

    def rotate(self):
        self._quarter = True
        self.change.rotate()
        self._turned()

    def mirror(self):
        self._quarter = False
        self.change.mirror()
        self._turned()

    def save(self):
        if self.saving:
            return
        if not self.change.anything():
            self.app.pop()
            return
        self.saving = True
        change, path = self.change, self.photo.path

        def work():
            image = library.load(path)
            if image.isNull():
                raise OSError("cannot be read")
            return library.save_copy(change.apply(image), path)

        def done(new):
            self.saving = False
            if isinstance(new, Exception):
                ztos.message(tr("It could not be saved", "Enregistrement impossible"), str(new))
                return
            import os
            photo = library.Photo(new, os.stat(new))
            # it stands with its original, whatever the hour
            self.g.lib.take(sorted([*self.g.lib.photos, photo], key=lambda p: (p.when, p.stamp), reverse=True))
            self.g.changed.emit()
            self.app.pop()
            self.on_saved(new)
        self.g.away(work, done, 9)

    def back(self) -> bool:
        if self.saving:
            return True
        if self.change.anything():
            ztos.message(tr("Leave without saving?", "Quitter sans enregistrer ?"), "",
                         (tr("leave", "quitter"), tr("stay", "rester")), lambda i: self.app.pop() if i == 0 else None)
            return True
        return False
