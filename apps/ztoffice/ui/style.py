"""Metro typography and simple drawn controls. No icon font dependency."""

import os
from functools import lru_cache

import ztos
from PySide6.QtCore import QLocale, QPointF, Qt
from PySide6.QtGui import QColor, QPainter, QPen, QPixmap, QPolygonF
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import (
    QHBoxLayout,
    QLabel,
    QPushButton,
    QScrollArea,
    QScroller,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

FR = os.getenv("ZTOFFICE_LANG", QLocale.system().name()).lower().startswith("fr")


def tr(en, fr):
    return fr if FR else en


# OutilsEnLigne light palette. Type labels use darker inks for contrast.
ACCENT = "#7759c5"
INK = "#1b1822"
MUTED = "#6b6375"
FILE_SURFACE = "#f4f3ec"  # Figma exports include the OEL surface behind the shadows.
SHEET_INK = "#107042"
TYPES = {
    "docx": ("#176cac", tr("Document", "Document"), tr("Travel journal", "Carnet de voyage")),
    "xlsx": (SHEET_INK, tr("Workbook", "Classeur"), tr("Monthly budget", "Budget mensuel")),
    "pptx": ("#8a570f", tr("Presentation", "Présentation"), tr("Photo workshop", "Atelier photo")),
}
STYLE = """
QWidget { background: transparent; color: %(ink)s; border: none; font-size: 16px; }
QWidget#ztosRoot {background: #fbfaf6;}
Hub, Picker {background: %(surface)s;}
QLineEdit, QTableView, QListWidget {background: white;}
#ztosDialog QLabel, #ztosDialog QPushButton { color: white; }
#ztosDialog QPushButton {border: 2px solid white;}
QPushButton { padding: 0; margin: 0; border: none; background: transparent; }
QPushButton:pressed { background: #ede8f6; }
FileRow:pressed {background: transparent;}
FileRow:pressed QLabel {color: %(accent)s;}
QPushButton:disabled { color: #a6a3ae; }
QScrollBar {background: transparent; width: 4px; height: 4px;}
QScrollBar::handle {background: #a6a3ae;}
QLineEdit {color: %(ink)s; border: 1px solid #97949e; padding: 6px; min-height: 25px; selection-background-color: %(accent)s; selection-color: white;}
QLineEdit:focus {border: 1px solid %(accent)s;}
QHeaderView::section {background: #f4f3ec; color: %(muted)s; border: 0; border-right: 1px solid #eae9e4; border-bottom: 1px solid #eae9e4; font-size: 13px;}
QTableView { gridline-color: #eae9e4; selection-background-color: #dcf3e6; selection-color: #0b5630; }
""" % dict(ink=INK, surface=FILE_SURFACE, muted=MUTED, accent=ACCENT)


def typography(widget, size, color=INK, weight=400):
    widget.setStyleSheet(f"font-size:{size}px; font-weight:{weight}; color:{color};")


def label(text, size=16, color=INK, weight=400):
    w = QLabel(text)
    w.setTextFormat(Qt.PlainText)
    typography(w, size, color, weight)
    w.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
    return w


def layout(parent=None, horizontal=False, margin=0, gap=0):
    box = (QHBoxLayout if horizontal else QVBoxLayout)(parent)
    box.setContentsMargins(margin, margin, margin, margin)
    box.setSpacing(gap)
    return box


def button(text, callback, color=INK, size=16):
    b = QPushButton(text)
    b.clicked.connect(lambda: callback())
    b.setFixedHeight(44)
    b.setCursor(Qt.PointingHandCursor)
    typography(b, size, color)
    return b


FILE_ICON_SIZE = 40


@lru_cache(maxsize=3)
def file_icon(ext):
    """Scale the 128-point Figma component, including its outer shadow."""
    pix = QPixmap()
    pix.loadFromData(ztos.resource(f"icons/{ext}.png"), "PNG")
    pix.setDevicePixelRatio(128 / FILE_ICON_SIZE)
    return pix


@lru_cache(maxsize=1)
def symbol(path, size):
    """Rasterize OEL vectors at phone resolution, preserving the square viewBox."""
    svg = QSvgRenderer(ztos.resource(path))
    pix = QPixmap(size * 3, size * 3)
    pix.fill(Qt.transparent)
    painter = QPainter(pix)
    svg.render(painter)
    painter.end()
    pix.setDevicePixelRatio(3)
    return pix


class Ring(QPushButton):
    def __init__(self, icon, title, callback):
        super().__init__()
        self.icon_name = icon
        self.setText(title)
        self.setAccessibleName(title)
        self.setCursor(Qt.PointingHandCursor)
        self.clicked.connect(lambda: callback())
        self.setFixedHeight(46)
        self.setMinimumWidth(86)

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        p.setPen(QPen(QColor(ACCENT if self.isDown() else INK), 2))
        p.drawEllipse(QPointF(16, 23), 14, 14)
        if self.icon_name == "+":
            p.drawLine(9, 23, 23, 23)
            p.drawLine(16, 16, 16, 30)
        else:
            p.drawPolyline(
                QPolygonF(
                    [
                        QPointF(x, y)
                        for x, y in [(9, 28), (9, 17), (14, 17), (16, 20), (23, 20), (23, 28), (9, 28)]
                    ]
                )
            )
        p.drawText(self.rect().adjusted(39, 0, 0, 0), Qt.AlignVCenter, self.text())


def scroller():
    area = QScrollArea()
    area.setWidgetResizable(True)
    area.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
    area.setFrameShape(QScrollArea.NoFrame)
    body = QWidget()
    inner = layout(body)
    inner.setAlignment(Qt.AlignTop)
    area.setWidget(body)
    QScroller.grabGesture(area.viewport(), QScroller.LeftMouseButtonGesture)
    return area, inner
