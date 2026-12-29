"""The hub's three pages and its wallpaper share one continuous scroll position."""

import math
import sys

import ztos
from PySide6.QtCore import QEasingCurve, QEvent, QPoint, QRectF, Qt, QTimer, QVariantAnimation
from PySide6.QtGui import QColor, QLinearGradient, QPainter, QPainterPath, QPixmap
from PySide6.QtWidgets import QApplication, QPushButton, QScroller, QWidget

from .style import FILE_SURFACE


class Folds(QWidget):
    # Each band is a seamless strip. Its width is the distance it travels
    # over a complete lap, so wrapping from Places to Recent never jumps.
    bands = (
        (0.76, 0.07, 0.50, "#b0e2ff", "#51bbfe"),
        (0.93, 0.32, 0.72, "#14ae5c", "#58d39a"),
        (1.12, 0.43, 0.63, "#f8d979", "#e8b931"),
        (1.33, 0.56, 0.84, "#e84855", "#ff7881"),
        (1.62, 0.75, 0.95, "#6444b0", "#7859c5"),
    )

    def __init__(self):
        super().__init__()
        self.travel = 0.0
        self.strips = []
        self.rest = {}

    def resizeEvent(self, event):
        self.strips.clear()
        self.rest.clear()

    def build(self):
        if self.strips:
            return
        # Only the source rectangles change during a swipe.
        h = self.height()
        for ratio, low, high, left, right in self.bands:
            w = max(1, round(self.width() * ratio))
            strip = QPixmap(w, h)
            strip.fill(Qt.transparent)
            p = QPainter(strip)
            p.setRenderHint(QPainter.Antialiasing)
            p.scale(w, h)
            path = QPainterPath()
            path.moveTo(0, low)
            path.cubicTo(0.17, low, 0.32, high, 0.62, high)
            path.cubicTo(0.83, high, 0.89, low, 1, low)
            path.lineTo(1, 1)
            path.lineTo(0, 1)
            gradient = QLinearGradient(0, 0, 1, 0)
            gradient.setColorAt(0, QColor(left))
            gradient.setColorAt(0.6, QColor(right))
            gradient.setColorAt(1, QColor(left))
            p.fillPath(path, gradient)
            p.end()
            self.strips.append(strip)

    def draw_strips(self, p):
        for strip in self.strips:
            offset = round(self.travel * strip.width() / 3) % strip.width()
            p.drawTiledPixmap(self.rect(), strip, QPoint(offset, 0))

    def paintEvent(self, event):
        self.build()
        p = QPainter(self)
        if self.travel != round(self.travel):
            self.draw_strips(p)  # Software fallback during motion.
            return
        # The live hub only needs three stills. Blend once at the strips'
        # native resolution, including on the handoff back from GLES.
        index = int(self.travel) % 3
        if index not in self.rest:
            image = QPixmap(self.size())
            image.fill(QColor(FILE_SURFACE))
            painter = QPainter(image)
            self.draw_strips(painter)
            painter.end()
            self.rest[index] = image
        p.drawPixmap(0, 0, self.rest[index])


class Panorama(QWidget):
    """Slide clipped page and wallpaper textures over the stationary live hub."""

    def __init__(self, hub):
        super().__init__(hub)
        self.hub = hub
        self.pages = []
        self.travel = 0.0
        self.position = 0
        self.down = None
        self.motion = QVariantAnimation(self)
        self.motion.setEasingCurve(QEasingCurve.OutCubic)
        self.motion.valueChanged.connect(self.place)
        self.motion.finished.connect(self._land)
        self._layer = None
        self._upload_failed = False
        self._sent = {}
        self._quiet = QTimer(self, singleShot=True)
        self._quiet.timeout.connect(self._prepare)
        QApplication.instance().installEventFilter(self)

    def currentWidget(self):
        return self.pages[self.position]

    def clear(self):
        self.motion.stop()
        self.down = None
        self._end()
        self._sent.clear()
        for page in self.pages:
            page.hide()
            page.deleteLater()
        self.pages.clear()

    def addWidget(self, page):
        # Axis arbitration happens here before any scroll, including when a
        # finger starts on a file button. Avoid a second grab by QScroller.
        QScroller.ungrabGesture(page.viewport())
        page.setParent(self)
        self.pages.append(page)
        page.verticalScrollBar().valueChanged.connect(self._schedule)
        page.show()

    def _schedule(self):
        self._quiet.start(150)

    def _prepare(self):
        if not self.isVisible() or self._layer is not None:
            return
        if self.down is not None or ztos._animating():
            self._schedule()
            return
        self._ready_layer(one=True)

    def _ready_layer(self, one=False):
        if self._upload_failed:
            return None
        layer = ztos._layer_of(self)
        if layer is None:
            return None
        try:
            if self._upload(layer, one):
                self._quiet.start(25)
        except RuntimeError as error:
            # A working GL context may still be unable to allocate a texture.
            # Keep this hub usable without disabling the SDK's other animations.
            self._upload_failed = True
            print("Bureau: using software panorama:", error, file=sys.stderr)
            return None
        return layer

    def _upload(self, layer, one=False):
        """Warm one missing texture at a time, or finish a cold cache on demand."""
        footer = self.hub.footer
        footer.build()
        ztos._solid(layer, "bureau-paper", QColor(FILE_SURFACE))
        for i, widget in enumerate(self.pages):
            key = ("office-page", i)
            stamp = (widget.size(), widget.widget().size(), widget.verticalScrollBar().value())
            if self._sent.get(key) != stamp or not layer.has(key):
                layer.upload(key, ztos._snapshot(widget, alpha=True))
                self._sent[key] = stamp
                if one:
                    return True
        for i, strip in enumerate(footer.strips):
            key = ("office-fold", i)
            if self._sent.get(key) != strip.cacheKey() or not layer.has(key):
                layer.upload(key, strip.toImage())
                self._sent[key] = strip.cacheKey()
                if one:
                    return True
        return False

    def _begin(self):
        if self._layer is not None:
            return
        layer = self._ready_layer()
        if layer is None:
            return
        self._quiet.stop()
        self._layer = layer
        layer.begin(self, self.window().rect(), self._quads)

    def _quads(self):
        from ztos._gl import Quad

        whole = QRectF(0, 0, 1, 1)
        origin = self.mapTo(self.window(), QPoint())
        x, y, w, h = origin.x(), origin.y(), self.width(), self.height()
        quads = [Quad.rect("bureau-paper", whole, x, y, w, h)]
        first = math.floor(self.travel)
        offset = (self.travel - first) * w
        for i, left, src, width in ((first, 0, offset, w - offset), (first + 1, w - offset, 0, offset)):
            if width > 0:
                key = ("office-page", i % len(self.pages))
                crop = QRectF(src / w, 0, width / w, 1)
                quads.append(Quad.rect(key, crop, x + left, y, width, h))

        footer = self.hub.footer
        origin = footer.mapTo(self.window(), QPoint())
        x, y, w, h = origin.x(), origin.y(), footer.width(), footer.height()
        quads.append(Quad.rect("bureau-paper", whole, x, y, w, h))
        for i, strip in enumerate(footer.strips):
            # Split at each wrap so the native renderer can clamp texture edges.
            tile = strip.width()
            src = (self.travel % 3) * tile / 3
            left = 0
            while left < w:
                width = min(tile - src, w - left)
                crop = QRectF(src / tile, 0, width / tile, 1)
                quads.append(Quad.rect(("office-fold", i), crop, x + left, y, width, h))
                left += width
                src = 0
        return quads

    def _end(self):
        if self._layer is not None:
            self._layer.end(self)
            self._layer = None

    def _land(self):
        self.travel = float(self.position)
        self._layout_pages()
        if self._layer is not None:
            self.hub.repaint()
            self._end()
        self._schedule()

    def place(self, travel):
        self.travel = travel
        if self._layer is not None:
            self._layer.update()
        else:
            self._layout_pages()

    def _layout_pages(self):
        n = len(self.pages)
        for i, page in enumerate(self.pages):
            distance = (i - self.travel + n / 2) % n - n / 2
            page.setGeometry(round(distance * self.width()), 0, self.width(), self.height())
        self.hub.footer.travel = self.travel
        self.hub.footer.update()

    def showEvent(self, event):
        self._schedule()

    def hideEvent(self, event):
        self.motion.stop()
        self.down = None
        self._end()
        self.travel = float(self.position)
        self._layout_pages()
        self._quiet.stop()

    def resizeEvent(self, event):
        self.motion.stop()
        self.down = None
        self._end()
        self._land()

    def select(self, index, animate=True):
        if not self.pages:
            return
        n = len(self.pages)
        self.position = index % n
        self.hub.highlight(self.position)
        self.motion.stop()
        target = self.position + n * round((self.travel - self.position) / n)
        distance = abs(target - self.travel)
        if not animate or distance < 0.002:
            self._land()
            return
        self._begin()
        self.motion.setDuration(round(120 + 110 * distance))
        self.motion.setStartValue(self.travel)
        self.motion.setEndValue(float(target))
        self.motion.start()

    def eventFilter(self, obj, event):
        kind = event.type()
        if kind not in (QEvent.MouseButtonPress, QEvent.MouseMove, QEvent.MouseButtonRelease):
            return False
        if not self.isVisible() or not isinstance(obj, QWidget):
            return False
        if kind == QEvent.MouseButtonPress:
            if event.button() != Qt.LeftButton or not (obj is self.hub or self.hub.isAncestorOf(obj)):
                return False
            if self.down is not None and self.down == event.globalPosition():
                return False
            self.down = event.globalPosition()
            self.start = self.travel
            # During a snap, the widgets underneath still represent the old page.
            self.axis = "x" if self._layer is not None else None
            self.target = obj
            self.time = event.timestamp()
            self.scroll = self.currentWidget().verticalScrollBar()
            self.top = self.scroll.value()
            self.motion.stop()
            return self.axis is not None
        if self.down is None:
            return False
        delta = event.globalPosition() - self.down
        dx, dy = delta.x(), delta.y()
        if self.axis is None and max(abs(dx), abs(dy)) > 9:
            self.axis = "x" if abs(dx) > abs(dy) else "y"
            w = self.target
            while w and w is not self.hub:
                if isinstance(w, QPushButton):
                    w.setDown(False)
                w = w.parentWidget()
        if self.axis == "x":
            self._begin()
            self.place(self.start - max(-1.0, min(1.0, dx / max(1, self.width()))))
        elif self.axis == "y":
            self.scroll.setValue(round(self.top - dy))
        if kind == QEvent.MouseButtonRelease:
            self.down = None
            index = self.position
            if self.axis == "x":
                flick = abs(dx) > 35 and event.timestamp() - self.time < 220
                if flick or abs(dx) > self.width() * 0.25:
                    index = round(self.start) + (1 if dx < 0 else -1)
                else:
                    index = round(self.start)
            if self.axis or self.travel != round(self.travel):
                self.select(index)
        return self.axis is not None
