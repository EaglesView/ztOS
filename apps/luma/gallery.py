"""Metro gallery with press-to-lift stickers. No chat model is loaded."""

import os
from collections import OrderedDict
from pathlib import Path

from PySide6.QtCore import (
    QAbstractListModel,
    QEasingCurve,
    QPointF,
    QRectF,
    QSize,
    Qt,
    QThreadPool,
    QTimer,
    QVariantAnimation,
    Signal,
)
from PySide6.QtGui import QColor, QImage, QImageReader, QPainter, QPen
from PySide6.QtWidgets import (
    QListView,
    QScroller,
    QStackedWidget,
    QStyledItemDelegate,
    QWidget,
)

import photos
import reading
from jobs import Job
from widgets import ACCENT, DIM, Icon, action, box, label, tr


def scan(folder, stop):
    paths = []
    for root, dirs, files in os.walk(folder):
        dirs[:] = [
            d
            for d in dirs
            if not d.startswith(".") and not (Path(root) == folder and d == "stickers")
        ]
        for name in files:
            if stop.is_set():
                return []
            if name.startswith(".") or name.rsplit(".", 1)[-1].lower() not in reading.IMAGES:
                continue
            path = Path(root) / name
            try:
                if path.is_file() and not path.is_symlink():
                    paths.append((path.stat().st_mtime_ns, path))
            except OSError:
                continue
    return [p for _, p in sorted(paths, reverse=True)]


def thumbnail(path, side):
    reader = QImageReader(str(path))
    reader.setAutoTransform(True)
    size = reader.size()
    if not size.isValid() or size.width() * size.height() > 16_000_000:
        return QImage()
    # A panorama may be many times wider than it is high. Bound decoding on both axes.
    size.scale(side, side, Qt.KeepAspectRatioByExpanding)
    if max(size.width(), size.height()) > side * 4:
        size.scale(side * 4, side * 4, Qt.KeepAspectRatio)
    reader.setScaledSize(size)
    return reader.read()


class Album(QAbstractListModel):
    decoded = Signal(object, QImage, int)

    def __init__(self, parent):
        super().__init__(parent)
        self.paths = []
        self.cache = OrderedDict()
        self.waiting = set()
        self.generation = 0
        self.pool = QThreadPool(self)
        self.pool.setMaxThreadCount(2)
        self.decoded.connect(self.receive, Qt.QueuedConnection)

    def reset(self, paths):
        self.beginResetModel()
        self.generation += 1
        self.pool.clear()
        self.paths = paths
        self.waiting.clear()
        self.cache.clear()
        self.endResetModel()

    def rowCount(self, parent=None):
        return 0 if parent and parent.isValid() else len(self.paths)

    def data(self, index, role=Qt.DisplayRole):
        if not index.isValid():
            return None
        i = index.row()
        path = self.paths[i]
        if role in (Qt.DisplayRole, Qt.AccessibleTextRole):
            return path.name
        if role != Qt.DecorationRole:
            return None
        if i in self.cache:
            self.cache.move_to_end(i)
            return self.cache[i]
        if i not in self.waiting:
            gen = self.generation
            self.waiting.add(i)
            self.pool.start(lambda: self.decoded.emit(i, thumbnail(path, 240), gen))
        return None

    def receive(self, i, image, gen):
        if gen != self.generation:
            return
        self.waiting.discard(i)
        self.cache[i] = image
        if len(self.cache) > 84:
            self.cache.popitem(last=False)
        index = self.index(i)
        self.dataChanged.emit(index, index, [Qt.DecorationRole])


class Tile(QStyledItemDelegate):
    def sizeHint(self, option, index):
        return self.parent().gridSize()

    def paint(self, p, option, index):
        rect = option.rect.adjusted(1, 1, -2, -2)
        p.fillRect(rect, QColor("#232329"))
        image = index.data(Qt.DecorationRole)
        if image is None:
            return
        if image.isNull():
            p.setPen(QColor(DIM))
            p.drawText(rect, Qt.AlignCenter, "…")
            return
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        size = min(image.width(), image.height())
        if image.hasAlphaChannel():
            fitted = image.size().scaled(rect.size(), Qt.KeepAspectRatio)
            r = QRectF(QPointF(), fitted)
            r.moveCenter(rect.center())
            p.drawImage(r, image)
        else:
            square = QRectF((image.width() - size) / 2, (image.height() - size) / 2, size, size)
            p.drawImage(QRectF(rect), image, square)


class Grid(QListView):
    def __init__(self):
        super().__init__()
        self.setViewMode(QListView.IconMode)
        self.setMovement(QListView.Static)
        self.setResizeMode(QListView.Adjust)
        self.setSelectionMode(QListView.NoSelection)
        self.setUniformItemSizes(True)
        self.setVerticalScrollMode(QListView.ScrollPerPixel)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setItemDelegate(Tile(self))
        QScroller.grabGesture(self.viewport(), QScroller.LeftMouseButtonGesture)

    def resizeEvent(self, event):
        super().resizeEvent(event)
        width = self.viewport().width()
        side = max(1, (width - 1) // max(3, width // 124))
        self.setGridSize(QSize(side, side))


def outlined(image):
    # The narrow white rim is only for the lifted preview. Keep exported alpha intact.
    rim = QImage(image.size(), QImage.Format_ARGB32_Premultiplied)
    rim.fill(Qt.white)
    rim.setAlphaChannel(image.convertToFormat(QImage.Format_Alpha8))
    result = QImage(image.width() + 8, image.height() + 8, QImage.Format_ARGB32_Premultiplied)
    result.fill(Qt.transparent)
    p = QPainter(result)
    for x, y in ((0, 3), (0, -3), (3, 0), (-3, 0), (2, 2), (-2, -2), (2, -2), (-2, 2)):
        p.drawImage(4 + x, 4 + y, rim)
    p.drawImage(4, 4, image)
    p.end()
    return result


class Canvas(QWidget):
    held = Signal(object)
    swipe = Signal(int)
    dismiss = Signal()

    def __init__(self):
        super().__init__()
        self.image = self.base = self.lifted = QImage()
        self.subject = None
        self.offset = QPointF()
        self.down = None
        self.busy = False
        self.press = QTimer(self, singleShot=True, interval=480)
        self.press.timeout.connect(self.hold)
        self.ring = QTimer(self, interval=32)
        self.ring.timeout.connect(self.ripple)
        self.angle = 0
        self.anim = QVariantAnimation(self, duration=320)
        self.anim.setStartValue(0.0)
        self.anim.setEndValue(1.0)
        self.anim.setEasingCurve(QEasingCurve.OutBack)
        self.anim.valueChanged.connect(self.update_frame)
        self.progress = 0.0
        self.setMinimumHeight(100)

    def ripple(self):
        self.angle = (self.angle + 12) % 360
        self.update(self.marker.toPoint().x() - 28, self.marker.toPoint().y() - 28, 56, 56)

    def update_frame(self, value):
        self.progress = value
        self.update()

    def display(self, image):
        self.image = image
        self.drop()
        self.fit()

    def drop(self):
        self.press.stop()
        self.ring.stop()
        self.anim.stop()
        self.subject = None
        self.lifted = QImage()
        self.down = None
        self.offset = QPointF()
        self.progress = 0.0
        self.update()

    def lift(self, subject):
        self.subject = subject
        self.fit()
        self.anim.start()

    def fit(self):
        if self.image.isNull() or self.size().isEmpty():
            self.base = QImage()
            return
        size = self.image.size().scaled(self.size(), Qt.KeepAspectRatio)
        self.frame = QRectF(QPointF(), size)
        self.frame.moveCenter(QRectF(self.rect()).center())
        self.base = self.image.scaled(size, Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
        if self.subject:
            cut, rect = self.subject
            scale = self.frame.width() / self.image.width()
            self.origin = QRectF(
                rect.x() * scale, rect.y() * scale, rect.width() * scale, rect.height() * scale
            )
            self.origin.translate(self.frame.topLeft())
            size = self.origin.size().toSize().expandedTo(QSize(1, 1))
            self.lifted = outlined(cut.scaled(size, Qt.IgnoreAspectRatio, Qt.SmoothTransformation))
        self.update()

    def resizeEvent(self, event):
        self.press.stop()
        self.fit()

    def mousePressEvent(self, event):
        if self.busy or self.base.isNull():
            return
        self.down = event.position()
        self.start_offset = self.offset
        if not self.subject and self.frame.contains(self.down):
            self.press.start()

    def mouseMoveEvent(self, event):
        if self.down is None:
            return
        if self.busy:
            self.down = event.position()
            return
        delta = event.position() - self.down
        if delta.manhattanLength() > 10:
            self.press.stop()
        if self.subject:
            self.offset = self.start_offset + delta
            self.update()

    def mouseReleaseEvent(self, event):
        self.press.stop()
        if self.down is None:
            return
        delta = event.position() - self.down
        self.down = None
        if self.busy:
            return
        if self.subject:
            if delta.manhattanLength() < 8 and not self.target().contains(event.position()):
                self.dismiss.emit()
        elif not self.busy and abs(delta.x()) > 52 and abs(delta.x()) > abs(delta.y()):
            self.swipe.emit(1 if delta.x() < 0 else -1)

    def hold(self):
        if self.down is None or self.busy or self.subject:
            return
        pos = self.down - self.frame.topLeft()
        x, y = pos.x() / self.frame.width(), pos.y() / self.frame.height()
        if 0 <= x < 1 and 0 <= y < 1:
            self.marker = QPointF(pos + self.frame.topLeft())
            self.ring.start()
            self.held.emit((x, y))

    def target(self):
        r = QRectF(self.origin)
        r.adjust(-4, -4, 4, 4)
        t = self.progress
        half = r.width() * 0.045 * t
        height = r.height() * 0.045 * t
        r.adjust(-half, -height, half, height)
        center = self.origin.center() + self.offset - QPointF(0, 14 * t)
        center.setX(max(18, min(self.width() - 18, center.x())))
        center.setY(max(18, min(self.height() - 18, center.y())))
        r.moveCenter(center)
        return r

    def paintEvent(self, event):
        if self.base.isNull():
            return
        p = QPainter(self)
        p.drawImage(self.frame.topLeft(), self.base)
        p.setRenderHint(QPainter.Antialiasing)
        if self.subject:
            p.fillRect(self.frame, QColor(0, 0, 0, int(165 * self.progress)))
            p.setRenderHint(QPainter.SmoothPixmapTransform)
            p.drawImage(self.target(), self.lifted)
        elif self.ring.isActive():
            p.setPen(QPen(QColor("white"), 3))
            p.drawEllipse(self.marker, 16, 16)
            p.setPen(QPen(QColor(ACCENT), 2))
            p.drawArc(
                QRectF(self.marker.x() - 20, self.marker.y() - 20, 40, 40),
                -self.angle * 16,
                215 * 16,
            )
        p.end()


class Gallery(QStackedWidget):
    def __init__(self, app, path=None):
        super().__init__()
        self.app = app
        self.job = None
        self.folder = photos.pictures()
        self.stickers = self.folder / "stickers"
        self.path = None
        self.album = Album(self)
        self.only_stickers = False
        self.browse = QWidget()
        body = box(self.browse)
        body.setContentsMargins(9, 8, 9, 8)
        body.addWidget(label(tr("gallery", "galerie"), 46, light=True))
        tabs = box(row=True, gap=14)
        self.all_tab = action("photos", lambda: self.refresh(False), size=25)
        self.sticker_tab = action(
            tr("stickers", "autocollants"), lambda: self.refresh(True), size=25
        )
        tabs.addWidget(self.all_tab, 2)
        tabs.addWidget(self.sticker_tab, 3)
        body.addLayout(tabs)
        self.notice = label("", 16, DIM)
        self.notice.setWordWrap(True)
        body.addWidget(self.notice)
        self.grid = Grid()
        self.grid.setModel(self.album)
        self.grid.clicked.connect(lambda index: self.open(self.album.paths[index.row()]))
        body.addWidget(self.grid, 1)
        self.addWidget(self.browse)

        self.viewer = QWidget()
        view = box(self.viewer)
        head = box(row=True, gap=4)
        head.addWidget(Icon("back", tr("Back", "Retour"), self.back))
        self.title = label("", 17)
        head.addWidget(self.title, 1)
        self.counter = label("", 14, DIM)
        self.counter.setContentsMargins(0, 0, 14, 0)
        head.addWidget(self.counter)
        view.addLayout(head)
        self.canvas = Canvas()
        self.canvas.held.connect(self.select)
        self.canvas.swipe.connect(self.adjacent)
        self.canvas.dismiss.connect(self.cancel)
        view.addWidget(self.canvas, 1)
        self.tools = QStackedWidget()
        self.tools.setFixedHeight(62)
        self.hint = label("", 16, DIM)
        self.hint.setWordWrap(True)
        self.hint.setAlignment(Qt.AlignCenter)
        self.tools.addWidget(self.hint)
        self.actions = QWidget()
        controls = box(self.actions, row=True, gap=8)
        controls.setContentsMargins(14, 0, 10, 0)
        self.save = action(tr("Save sticker", "Enregistrer"), self.store, ACCENT, 22)
        controls.addWidget(self.save, 2)
        controls.addWidget(action(tr("Cancel", "Annuler"), self.cancel), 1)
        self.tools.addWidget(self.actions)
        view.addWidget(self.tools)
        self.addWidget(self.viewer)
        app.qt.aboutToQuit.connect(self.shutdown)
        self.refresh(False, path)

    def run(self, kind, work, done):
        self.kind = kind
        self.done = done
        self.canvas.busy = True
        self.canvas.update()
        self.job = Job(work)
        self.job.finished.connect(self.finish)
        self.job.start()

    def finish(self):
        job, self.job = self.job, None
        done, self.done = self.done, None
        self.canvas.busy = False
        self.canvas.ring.stop()
        self.canvas.update()
        if job.stop.is_set() or job.error:
            if self.currentWidget() == self.browse:
                self.notice.setText(job.error)
                self.notice.setVisible(bool(job.error))
            elif self.canvas.subject:
                self.tools.setCurrentWidget(self.actions)
                self.title.setText(job.error)
            else:
                self.message(job.error or self.instruction())
        else:
            done(job.value)
        job.deleteLater()

    def refresh(self, stickers, path=None):
        if self.job:
            return
        self.only_stickers = stickers
        for tab, selected in ((self.all_tab, not stickers), (self.sticker_tab, stickers)):
            tab.setStyleSheet(
                "font-size:25px;font-weight:300;color:" + (ACCENT if selected else DIM)
            )
        folder = self.stickers if stickers else self.folder
        self.notice.setText(tr("Loading…", "Chargement…"))
        self.notice.show()
        self.album.reset([])

        def loaded(paths):
            self.album.reset(paths)
            self.notice.setVisible(not paths)
            if not paths:
                self.notice.setText(
                    tr(
                        "Hold a subject in a photo to save a sticker.",
                        "Maintenez un sujet pour créer un autocollant.",
                    )
                    if stickers
                    else tr("No photos in ", "Aucune photo dans ") + str(folder)
                )
            if path:
                self.open(path)

        self.run("scan", lambda j: scan(folder, j.stop), loaded)

    def message(self, text):
        self.tools.setCurrentWidget(self.hint)
        self.hint.setText(text)

    def instruction(self):
        return tr("Hold a subject to lift it", "Maintenez un sujet pour le détacher")

    def open(self, path):
        if self.job:
            return
        self.path = path
        self.setCurrentWidget(self.viewer)
        self.title.setText(
            self.title.fontMetrics().elidedText(
                path.name, Qt.ElideMiddle, max(120, self.width() - 147)
            )
        )
        self.counter.setText(
            f"{self.album.paths.index(path) + 1} / {len(self.album.paths)}"
            if path in self.album.paths
            else ""
        )
        self.canvas.display(QImage())
        self.message(tr("Loading…", "Chargement…"))

        def loaded(image):
            self.canvas.display(image)
            self.message(self.instruction())

        self.run("open", lambda j: photos.load(path), loaded)

    def adjacent(self, step):
        if self.path in self.album.paths and not self.job:
            index = self.album.paths.index(self.path) + step
            if 0 <= index < len(self.album.paths):
                self.open(self.album.paths[index])

    def select(self, point):
        if self.job or self.canvas.subject:
            return
        image = self.canvas.image
        self.message(tr("Finding subject…", "Détourage…"))

        def ready(result):
            self.canvas.lift(result)
            self.tools.setCurrentWidget(self.actions)

        self.run("cutout", lambda job: photos.sticker(image, point, job.stop), ready)

    def cancel(self):
        if not self.job:
            self.canvas.drop()
            self.message(self.instruction())

    def store(self):
        if self.job or not self.canvas.subject:
            return
        cut, _ = self.canvas.subject
        source = self.path
        self.message(tr("Saving…", "Enregistrement…"))

        def saved(path):
            if self.only_stickers:
                self.album.reset([path, *self.album.paths])
            self.canvas.drop()
            self.message(tr("Saved to stickers", "Ajouté aux autocollants"))

        self.run(
            "save", lambda job: photos.save_copy(cut, source, self.stickers, tag="sticker"), saved
        )

    def back(self):
        if self.job:
            if self.kind != "save":
                self.job.stop.set()
            return True
        if self.canvas.subject:
            self.cancel()
        elif self.currentWidget() == self.viewer:
            self.canvas.display(QImage())
            self.setCurrentWidget(self.browse)
        elif self.only_stickers:
            self.refresh(False)
        else:
            return False
        return True

    def shutdown(self):
        self.album.pool.clear()
        if self.job:
            self.job.stop.set()
            self.job.wait()
        self.album.pool.waitForDone()
