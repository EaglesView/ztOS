"""Zorro's Metro controls, artwork and local-only Markdown viewer."""

import math
import os

import ztos
from PySide6.QtCore import QLocale, QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import (
    QColor,
    QPainter,
    QPainterPath,
    QPen,
    QTextDocument,
    QTextOption,
)
from PySide6.QtWidgets import (
    QHBoxLayout,
    QLabel,
    QPushButton,
    QScrollArea,
    QScroller,
    QSizePolicy,
    QTextEdit,
    QVBoxLayout,
    QWidget,
)

FR = (
    os.environ.get("ZORRO_LANG", os.environ.get("LUMA_LANG", QLocale.system().name()))
    .lower()
    .startswith("fr")
)
ACCENT, DIM, WHITE = "#ff5668", "#a8acb9", "#f6f8ff"
STYLE = """
QWidget {background: transparent; border: 0; color: #f6f8ff; font-size: 17px;}
QWidget#ztosRoot {background: #000;}
QPushButton {text-align: left; padding: 0;}
QPushButton:pressed {background: #3d0e1d;}
QPushButton:disabled {color: #62636d;}
QScrollBar {width: 3px; height: 3px;}
QScrollBar::handle {background: #6d7480;}
QTextEdit {selection-background-color: #9f2336;}
QTextEdit#composer {background: #f5f6fa; color: black; padding: 6px 9px;}
QTextEdit#composer:focus {background: white; border-bottom: 3px solid #ff5668;}
#ztosDialog QPushButton {border:2px solid white;}
"""


def tr(en, fr):
    return fr if FR else en


def box(parent=None, row=False, margin=0, gap=0):
    b = (QHBoxLayout if row else QVBoxLayout)(parent)
    b.setContentsMargins(margin, margin, margin, margin)
    b.setSpacing(gap)
    return b


def label(text, size=17, color=WHITE, light=False):
    w = QLabel(text)
    w.setTextFormat(Qt.PlainText)
    w.setStyleSheet(f"font-size:{size}px;color:{color};font-weight:{300 if light else 400}")
    return w


def action(text, fn, color=WHITE, size=19):
    w = QPushButton(text)
    w.setMinimumHeight(44)
    w.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
    w.setStyleSheet(f"font-size:{size}px;color:{color};font-weight:350")
    w.clicked.connect(lambda: fn())
    return w


def scroll():
    view = QScrollArea()
    view.setWidgetResizable(True)
    view.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
    body = QWidget()
    rows = box(body)
    rows.setAlignment(Qt.AlignTop)
    view.setWidget(body)
    QScroller.grabGesture(view.viewport(), QScroller.LeftMouseButtonGesture)
    return view, rows


class Icon(QPushButton):
    def __init__(self, glyph, accessible, fn, color=WHITE):
        super().__init__()
        self.glyph, self.color = glyph, color
        self.setAccessibleName(accessible)
        self.setFixedSize(44, 48)
        self.clicked.connect(lambda: fn())

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        p.translate(22, 24)
        color = QColor(ACCENT if self.isDown() else self.color)
        if not self.isEnabled():
            color = QColor("#62636d")
        p.setPen(QPen(color, 1.9, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        g = self.glyph
        if g not in ("attach", "copy", "close"):
            p.drawEllipse(QPointF(), 15, 15)
        if g == "history":
            p.drawLine(0, -8, 0, 0)
            p.drawLine(0, 0, 6, 4)
        elif g in ("new", "close"):
            if g == "close":
                p.rotate(45)
            p.drawLine(-8, 0, 8, 0)
            p.drawLine(0, -8, 0, 8)
        elif g in ("send", "back"):
            if g == "back":
                p.rotate(180)
            p.drawLine(-8, 0, 8, 0)
            p.drawLine(1, -7, 8, 0)
            p.drawLine(1, 7, 8, 0)
        elif g == "stop":
            p.fillRect(-6, -6, 12, 12, color)
        elif g == "copy":
            p.drawRect(-4, -6, 12, 15)
            p.drawLine(-8, 5, -8, -10)
            p.drawLine(-8, -10, 4, -10)
        elif g == "attach":
            p.rotate(40)
            path = QPainterPath(QPointF(7, 2))
            path.lineTo(7, 7)
            path.cubicTo(7, 16, -7, 16, -7, 7)
            path.lineTo(-7, -8)
            path.cubicTo(-7, -15, 3, -15, 3, -8)
            path.lineTo(3, 6)
            path.cubicTo(3, 10, -2, 10, -2, 6)
            path.lineTo(-2, -5)
            p.drawPath(path)


class Mask(QWidget):
    """Share the hand-drawn vector mark with the launcher."""

    def __init__(self):
        super().__init__()
        from PySide6.QtSvg import QSvgRenderer

        self.art = QSvgRenderer(ztos.resource("icon.svg"), self)
        self.setMinimumHeight(84)
        self.setMaximumHeight(196)

    def paintEvent(self, event):
        scale = min((self.width() - 8) / 224, (self.height() - 6) / 176)
        w, h = 224 * scale, 176 * scale
        p = QPainter(self)
        self.art.render(p, QRectF((self.width() - w) / 2, (self.height() - h) / 2, w, h))


class Composer(QTextEdit):
    submit = Signal()

    def __init__(self):
        super().__init__()
        self.setObjectName("composer")
        self.setPlaceholderText(tr("Ask me anything", "Votre question"))
        self.setAcceptRichText(False)
        self.setFocusPolicy(Qt.ClickFocus)
        self.setTabChangesFocus(True)
        self.setFixedHeight(46)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.document().setDocumentMargin(0)
        self.document().documentLayout().documentSizeChanged.connect(self.fit)

    def fit(self, size):
        height = max(46, min(112, int(size.height()) + 20))
        if self.height() != height:
            self.setFixedHeight(height)
            if self.hasFocus():
                QTimer.singleShot(0, lambda: ztos.osk(True, self) if self.hasFocus() else None)

    def keyPressEvent(self, event):
        if (
            event.key() in (Qt.Key_Return, Qt.Key_Enter)
            and not event.modifiers() & Qt.ShiftModifier
        ):
            self.submit.emit()
        else:
            super().keyPressEvent(event)

    def focusInEvent(self, event):
        super().focusInEvent(event)
        ztos.osk(True, self)

    def focusOutEvent(self, event):
        ztos.osk(False)
        super().focusOutEvent(event)


class SafeDocument(QTextDocument):
    def loadResource(self, kind, url):
        # A Markdown image must never read a local path or contact a remote host.
        return None


class Markdown(QTextEdit):
    def __init__(self):
        super().__init__()
        self.setReadOnly(True)
        self.setFocusPolicy(Qt.NoFocus)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setWordWrapMode(QTextOption.WrapAtWordBoundaryOrAnywhere)
        self.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        self.setAttribute(Qt.WA_TransparentForMouseEvents)
        doc = SafeDocument(self)
        self.setDocument(doc)
        doc.setDocumentMargin(0)
        doc.setDefaultStyleSheet(
            "a {color:#ff5668;} pre, code {color:#ffacb4;} h1 {font-size:24px;}"
        )
        doc.documentLayout().documentSizeChanged.connect(self.fit)
        self.setFixedHeight(27)

    def render_text(self, text):
        from PySide6.QtGui import QTextCursor

        doc = self.document()
        doc.setMarkdown(text, QTextDocument.MarkdownDialectGitHub | QTextDocument.MarkdownNoHTML)
        block = doc.begin()
        while block.isValid():
            fmt = block.blockFormat()
            if fmt.nonBreakableLines():
                fmt.setNonBreakableLines(False)
                QTextCursor(block).setBlockFormat(fmt)
            block = block.next()
        self.fit(doc.size())

    def fit(self, size):
        self.setFixedHeight(max(26, math.ceil(size.height()) + 4))
