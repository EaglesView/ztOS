from pathlib import Path

from PySide6.QtCore import QPointF, QStandardPaths, Qt
from PySide6.QtGui import QColor, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (
    QLabel,
    QLineEdit,
    QPushButton,
    QSizePolicy,
    QWidget,
)

from .backend import state
from .panorama import Folds, Panorama
from .style import (
    ACCENT,
    FILE_ICON_SIZE,
    INK,
    MUTED,
    TYPES,
    Ring,
    button,
    file_icon,
    label,
    layout,
    symbol,
    scroller,
    tr,
    typography,
)


def documents():
    path = QStandardPaths.writableLocation(QStandardPaths.DocumentsLocation)
    return Path(path) if path and Path(path).is_dir() else Path.home()


class FileRow(QPushButton):
    def __init__(self, ext, title, subtitle, action):
        super().__init__()
        self.setFixedHeight(73)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.setAccessibleName(title)
        self.setCursor(Qt.PointingHandCursor)
        self.clicked.connect(lambda: action())
        box = layout(self, True)
        self.art = file_icon(ext)
        # Figma's DOCX shadow extends four pixels above the component frame.
        self.art_top = 4 / self.art.devicePixelRatio() if ext == "docx" else 0
        box.addSpacing(52)
        details = layout()
        self.title = title
        self.name = label(title, 21, INK, 350)
        self.sub = label(subtitle, 13, MUTED)
        details.addStretch()
        details.addWidget(self.name)
        details.addWidget(self.sub)
        details.addStretch()
        box.addLayout(details, 1)
        for child in self.findChildren(QLabel):
            child.setAttribute(Qt.WA_TransparentForMouseEvents)

    def paintEvent(self, event):
        super().paintEvent(event)
        painter = QPainter(self)
        painter.setRenderHint(QPainter.SmoothPixmapTransform)
        width = self.art.deviceIndependentSize().width()
        top = (self.height() - FILE_ICON_SIZE) / 2 - self.art_top
        painter.drawPixmap(QPointF(24 - width / 2, top), self.art)

    def resizeEvent(self, e):
        super().resizeEvent(e)
        self.name.setText(
            self.name.fontMetrics().elidedText(self.title, Qt.ElideMiddle, self.width() - 52)
        )


class Pin(QPushButton):
    def __init__(self, active, callback):
        super().__init__()
        self.active = active
        self.setFixedSize(42, 54)
        self.setAccessibleName(tr("Unpin", "Détacher") if active else tr("Pin", "Épingler"))
        self.clicked.connect(lambda: callback())
        self.setCursor(Qt.PointingHandCursor)

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        p.translate(21, 27)
        p.rotate(35)
        p.setPen(QPen(QColor(ACCENT if self.active else "#97949e"), 1.6))
        if self.active:
            p.setBrush(QColor(ACCENT))
        shape = QPainterPath()
        shape.moveTo(-5, -9)
        for x, y in [(5, -9), (4, -7), (4, 0), (7, 3), (-7, 3), (-4, 0), (-4, -7), (-5, -9)]:
            shape.lineTo(x, y)
        p.drawPath(shape)
        p.drawLine(0, 3, 0, 11)


class Hub(QWidget):
    def __init__(self, root):
        super().__init__()
        self.setAttribute(Qt.WA_StyledBackground)
        self.root = root
        outer = layout(self)
        box = layout()
        outer.addLayout(box, 1)
        box.setContentsMargins(20, 19, 12, 0)
        header = layout(horizontal=True, gap=10)
        mark = QLabel()
        mark.setPixmap(symbol("icon.svg", 60))
        header.addWidget(mark)
        header.addWidget(label("Bureau", 61, INK, 300), 1)
        box.addLayout(header)
        self.tabs = layout(horizontal=True, gap=16)
        self.buttons = []
        for i, title in enumerate(
            [tr("recent", "récents"), tr("pinned", "épinglés"), tr("places", "lieux")]
        ):
            tab = button(title, lambda i=i: self.page.select(i), size=28)
            self.tabs.addWidget(tab)
            self.buttons.append(tab)
        self.tabs.addStretch()
        box.addLayout(self.tabs)
        bar = layout(horizontal=True, gap=14)
        self.new = Ring("+", tr("new", "nouveau"), root.new)
        self.open = Ring("open", tr("open", "ouvrir"), root.browse)
        bar.addWidget(self.new, 1)
        bar.addWidget(self.open, 1)
        bar.addStretch(1)
        box.addLayout(bar)
        box.addSpacing(13)
        self.footer = Folds()
        self.page = Panorama(self)
        box.addWidget(self.page, 1)
        outer.addWidget(self.footer)
        self.refresh()

    def resizeEvent(self, event):
        self.footer.setFixedHeight(min(130, max(46, round(self.height() * 0.17))))
        self.highlight(self.page.position)
        super().resizeEvent(event)

    def highlight(self, index):
        size = max(20, min(29, round(self.width() / 14)))
        for j, w in enumerate(self.buttons):
            typography(w, size, ACCENT if index == j else MUTED, 300)

    def refresh(self):
        self.page.clear()
        for section in ("recent", "pinned", "places"):
            view, rows = scroller()
            self.page.addWidget(view)
            if section == "places":
                for folder in dict.fromkeys(
                    [documents(), Path.home() / "Downloads", Path.home(), Path("/")]
                ):
                    if folder.is_dir():
                        rows.addWidget(
                            button(
                                str(folder.name or "/"), lambda f=folder: self.root.browse(f), size=21
                            )
                        )
                continue
            if section == "recent":
                for path in sorted(state().glob("*.draft.*")):
                    ext = path.suffix[1:]
                    if ext in TYPES:
                        rows.addWidget(
                            FileRow(
                                ext,
                                tr("Recover draft", "Récupérer"),
                                path.name,
                                lambda p=path: self.root.load(p, recovery=True),
                            )
                        )
            paths = self.root.history[section]
            if not paths and section == "pinned":
                text = label(
                    tr("Pin a recent file to keep it here.", "Épinglez ici un fichier récent."),
                    17,
                    MUTED,
                )
                text.setWordWrap(True)
                rows.addWidget(text)
            for item in paths:
                path = Path(item)
                ext = path.suffix[1:].lower()
                if ext not in TYPES:
                    continue
                line = layout(horizontal=True)
                line.addWidget(
                    FileRow(ext, path.name, path.parent.name or "/", lambda p=path: self.root.load(p)), 1
                )
                line.addWidget(
                    Pin(item in self.root.history["pinned"], lambda key=item: self.root.pin(key))
                )
                rows.addLayout(line)
            if section == "recent":
                rows.addSpacing(8)
                rows.addWidget(label(tr("EXAMPLES", "EXEMPLES"), 12, ACCENT, 600))
                rows.addSpacing(4)
                for ext, (_, name, title) in TYPES.items():
                    rows.addWidget(
                        FileRow(
                            ext,
                            title,
                            name + "  ·  ." + ext,
                            lambda k=ext: self.root.load(kind=k, sample=True),
                        )
                    )
        self.page.select(self.page.position, False)


class Picker(QWidget):
    """Single-window file picker so Back and the phone keyboard stay in the app."""

    def __init__(self, root, folder=None, name=None):
        super().__init__()
        self.setAttribute(Qt.WA_StyledBackground)
        self.root = root
        self.folder = folder
        self.save_name = name
        box = layout(self, margin=16, gap=6)
        title = (
            tr("save a copy", "enregistrer")
            if name
            else tr("open", "ouvrir")
            if folder
            else tr("new", "nouveau")
        )
        header = layout(horizontal=True)
        header.addWidget(label(title, 30, ACCENT, 300), 1)
        header.addWidget(button(tr("cancel", "annuler"), root.resume))
        box.addLayout(header)
        if folder is None:
            for ext, (_, kind, _) in TYPES.items():
                box.addWidget(FileRow(ext, kind, "." + ext, lambda k=ext: root.load(kind=k)))
            box.addStretch()
            return
        self.address = button("", self.up, MUTED, 14)
        box.addWidget(self.address)
        self.box = box
        self.view = None
        self.show_folder(folder)
        if name:
            self.name = QLineEdit(name)
            self.name.setMaxLength(200)
            box.addWidget(self.name)
            self.name.returnPressed.connect(self.save)
            box.addWidget(button(tr("save a copy", "enregistrer une copie"), self.save, ACCENT, 19))

    def up(self):
        self.show_folder(self.folder.parent)

    def show_folder(self, folder):
        try:
            files = sorted(
                [
                    p
                    for p in folder.iterdir()
                    if not p.name.startswith(".")
                    and (p.is_dir() or (p.is_file() and p.suffix[1:].lower() in TYPES))
                ],
                key=lambda p: (not p.is_dir(), p.name.casefold()),
            )
        except OSError as e:
            self.root.error(str(e))
            return
        self.folder = folder
        if self.view:
            self.box.removeWidget(self.view)
            self.view.deleteLater()
        self.view, rows = scroller()
        self.box.insertWidget(2, self.view, 1)
        self.address.setText(
            "↑   " + self.address.fontMetrics().elidedText(str(folder), Qt.ElideLeft, 260)
        )
        for p in files:
            if p.is_dir():
                w = button("›   " + p.name, lambda p=p: self.show_folder(p), size=18)
                w.setStyleSheet("text-align:left; font-size:18px")
                rows.addWidget(w)
            elif not self.save_name:
                rows.addWidget(
                    FileRow(
                        p.suffix[1:].lower(), p.name, p.suffix[1:].upper(), lambda p=p: self.root.load(p)
                    )
                )
        if not rows.count():
            rows.addWidget(
                label(tr("No folders or supported files", "Aucun dossier ou fichier compatible"), 15, MUTED)
            )

    def save(self):
        name = self.name.text().strip()
        if not name or name in (".", "..") or "/" in name:
            self.root.error(tr("Choose a filename", "Choisissez un nom"))
            return
        ext = "." + self.root.kind
        if not name.lower().endswith(ext):
            name += ext
        self.root.request("save", path=str(self.folder / name))
