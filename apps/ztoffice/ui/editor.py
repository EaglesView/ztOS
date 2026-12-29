"""Native views of the active OEL document. Qt holds no authoritative file model."""

from PySide6.QtCore import (
    QAbstractTableModel,
    QEvent,
    QPointF,
    QRectF,
    Qt,
    QTimer,
)
from PySide6.QtGui import QColor, QFont, QPainter, QTextLayout, QTextOption
from PySide6.QtWidgets import (
    QAbstractItemView,
    QApplication,
    QComboBox,
    QLineEdit,
    QPushButton,
    QScroller,
    QSizePolicy,
    QStackedWidget,
    QTableView,
    QTextEdit,
    QWidget,
)

from .style import INK, MUTED, SHEET_INK, TYPES, button, label, layout, scroller, tr, typography


def column(i):
    s = ""
    while i >= 0:
        s = chr(i % 26 + 65) + s
        i = i // 26 - 1
    return s


class Grid(QAbstractTableModel):
    def __init__(self, parent):
        super().__init__(parent)
        self.cells = {}
        self.nrows = 100
        self.ncols = 26

    def load(self, data):
        self.beginResetModel()
        self.cells = {
            (r, c): (text, edit, formula, number) for r, c, text, edit, formula, number in data["cells"]
        }
        self.nrows = min(1048576, max([100] + [r + 20 for r, c in self.cells]))
        self.ncols = min(16384, max([26] + [c + 5 for r, c in self.cells]))
        self.endResetModel()

    def rowCount(self, parent=None):
        return self.nrows

    def columnCount(self, parent=None):
        return self.ncols

    def headerData(self, i, axis, role):
        if role == Qt.DisplayRole:
            return column(i) if axis == Qt.Horizontal else str(i + 1)

    def data(self, index, role):
        cell = self.cells.get((index.row(), index.column()))
        if cell is None:
            return
        text, _, formula, number = cell
        if role == Qt.DisplayRole:
            return text
        if role == Qt.TextAlignmentRole:
            return Qt.AlignVCenter | (Qt.AlignRight if number else Qt.AlignLeft)
        if role == Qt.ForegroundRole and formula:
            return QColor(SHEET_INK)
        if role == Qt.FontRole and index.row() == 0:
            font = QFont()
            font.setBold(True)
            return font

    def cell(self, r, c):
        return self.cells.get((r, c), ("", "", False, False))


class Sheet(QWidget):
    def __init__(self, editor):
        super().__init__()
        self.editor = editor
        self.sheet = None
        self.data = {}
        self.row = 0
        self.col = 0
        self.box = layout(self)
        self.pages = QStackedWidget()
        self.grid = Grid(self)
        self.table = QTableView()
        self.table.setModel(self.grid)
        self.table.installEventFilter(self)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.setHorizontalScrollMode(QAbstractItemView.ScrollPerPixel)
        self.table.setVerticalScrollMode(QAbstractItemView.ScrollPerPixel)
        self.table.horizontalHeader().setDefaultSectionSize(99)
        self.table.verticalHeader().setDefaultSectionSize(37)
        self.table.verticalHeader().setFixedWidth(40)
        self.table.verticalHeader().setDefaultAlignment(Qt.AlignCenter)
        self.table.verticalHeader().setSectionsClickable(True)
        self.table.verticalHeader().sectionClicked.connect(self.row_view)
        self.table.selectionModel().currentChanged.connect(self.select)
        self.table.doubleClicked.connect(lambda _: self.edit())
        QScroller.grabGesture(self.table.viewport(), QScroller.LeftMouseButtonGesture)
        self.pages.addWidget(self.table)
        self.box.addWidget(self.pages, 1)
        bar = layout(horizontal=True)
        self.where = button("A1", self.toggle, SHEET_INK, 15)
        self.where.setMinimumWidth(52)
        self.value = button("", self.edit, MUTED)
        self.value.setStyleSheet("text-align:left; padding: 0 5px; background:#f2f6f4")
        self.value.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        bar.addWidget(self.where)
        bar.addWidget(self.value, 1)
        self.tabs = QComboBox()
        self.tabs.setStyleSheet(
            "QComboBox {color:#107042; font-size:14px; padding:4px;} QAbstractItemView {background:white;color:black;}"
        )
        self.tabs.setMaximumWidth(112)
        self.tabs.activated.connect(lambda i: editor.root.request("view", sheet=self.tabs.itemData(i)))
        bar.addWidget(self.tabs)
        self.box.addLayout(bar)
        self.form = None

    def eventFilter(self, obj, event):
        if obj is self.table and event.type() == QEvent.KeyPress and self.table.currentIndex().isValid():
            if event.modifiers() & Qt.ControlModifier:
                if event.key() == Qt.Key_C:
                    QApplication.clipboard().setText(self.grid.cell(self.row, self.col)[0])
                    return True
                if event.key() == Qt.Key_V:
                    self.edit()
                    self.editor.field.paste()
                    return True
            elif event.key() in (Qt.Key_Return, Qt.Key_Enter, Qt.Key_F2):
                self.edit()
                return True
            elif event.text() and event.text().isprintable() and not event.modifiers() & Qt.AltModifier:
                self.edit()
                self.editor.field.setText(event.text())
                return True
        return False

    def toggle(self):
        if self.pages.currentIndex() == 1:
            self.pages.setCurrentIndex(0)
        else:
            self.row_view(self.row)

    def select(self, idx, *_):
        if idx.isValid():
            self.row, self.col = idx.row(), idx.column()
            self.where.setText(column(self.col) + str(self.row + 1))
            text = self.grid.cell(self.row, self.col)[1]
            self.value.setText(text or tr("Tap to edit", "Modifier la cellule"))
            self.value.setToolTip(text)

    def edit(self):
        text = self.grid.cell(self.row, self.col)[1]
        self.editor.start_edit(text, self.where.text(), {"row": self.row, "col": self.col})

    def load(self, data):
        self.data = data
        switched = self.sheet != data["sheet"]
        self.sheet = data["sheet"]
        self.tabs.clear()
        for key, name in data["sheets"]:
            self.tabs.addItem(name, key)
        self.tabs.setCurrentIndex(self.tabs.findData(self.sheet))
        self.grid.load(data)
        for header in [self.table.horizontalHeader(), self.table.verticalHeader()]:
            for i in range(header.count()) if header.hiddenSectionCount() else ():
                if header.isSectionHidden(i):
                    header.showSection(i)
        for first, last in data["hidden"]:
            for col in range(first, min(last + 1, self.grid.ncols)):
                self.table.hideColumn(col)
        for r in data["rows"]:
            self.table.hideRow(r)
        if switched:
            self.row = self.col = 0
            self.pages.setCurrentIndex(0)
        self.table.setCurrentIndex(self.grid.index(self.row, self.col))
        if self.pages.currentIndex() == 1:
            self.row_view(self.row)

    def row_view(self, r):
        if self.form:
            self.pages.removeWidget(self.form)
            self.form.deleteLater()
        self.form, rows = scroller()
        self.pages.addWidget(self.form)
        self.pages.setCurrentWidget(self.form)
        rows.setContentsMargins(14, 2, 14, 6)
        nav = layout(horizontal=True, gap=12)
        nav.addWidget(button(tr("‹ grid", "‹ grille"), self.toggle, SHEET_INK))
        nav.addWidget(label(tr("row ", "ligne ") + str(r + 1), 23), 1)
        for step in [-1, 1]:
            target = r + step
            while 0 <= target < self.grid.nrows and self.table.isRowHidden(target):
                target += step
            b = button("←" if step == -1 else "→", lambda t=target: self.row_view(t), size=22)
            b.setFixedWidth(46)
            b.setEnabled(0 <= target < self.grid.nrows)
            nav.addWidget(b)
        rows.addLayout(nav)
        self.table.setCurrentIndex(self.grid.index(r, self.col))
        cols = sorted({c for rr, c in self.grid.cells if rr in (0, r)} | {self.col})
        for c in cols:
            if self.table.isColumnHidden(c):
                continue
            cell = self.grid.cell(r, c)
            caption = self.grid.cell(0, c)[0] if r else ""
            rows.addWidget(label(caption or column(c), 14, MUTED))
            w = button(cell[0] or "—", lambda c=c: self.edit_field(r, c))
            w.setStyleSheet(
                "text-align:left; font-size:20px; color:#107042; border-bottom:1px solid #ddd;"
            )
            rows.addWidget(w)
            rows.addSpacing(9)

    def edit_field(self, r, c):
        self.table.setCurrentIndex(self.grid.index(r, c))
        self.edit()


class TextBlock(QPushButton):
    """Use the same line metrics to measure and draw reflowed paragraphs."""

    def __init__(self, text, color, heading, editable):
        super().__init__()
        self.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        self.setAccessibleName(text)
        self.ink = QColor(color)
        self.editable = editable
        self.setCursor(Qt.PointingHandCursor if editable else Qt.ArrowCursor)
        f = self.font()
        f.setPixelSize(28 if heading else 18)
        f.setWeight(QFont.Light if heading else QFont.Normal)
        self.lines = QTextLayout(text.replace("\n", "\u2028"), f)
        opt = QTextOption()
        opt.setWrapMode(QTextOption.WrapAtWordBoundaryOrAnywhere)
        self.lines.setTextOption(opt)

    tap = None

    def mouseReleaseEvent(self, event):
        self.tap = event.position().toPoint()
        super().mouseReleaseEvent(event)

    def resizeEvent(self, event):
        super().resizeEvent(event)
        y = 8
        self.lines.beginLayout()
        while True:
            line = self.lines.createLine()
            if not line.isValid():
                break
            line.setLineWidth(max(10, self.width() - 4))
            line.setPosition(QPointF(0, y))
            y += line.height() + 1
        self.lines.endLayout()
        self.setFixedHeight(max(48, int(y) + 9 + (0 if self.editable else 20)))

    def paintEvent(self, event):
        p = QPainter(self)
        if self.editable and self.isDown():
            p.fillRect(self.rect(), QColor("#ede8f6"))
        p.setPen(self.ink)
        self.lines.draw(p, QPointF())
        if not self.editable:
            p.setPen(QColor(MUTED))
            f = p.font()
            f.setPixelSize(12)
            p.setFont(f)
            p.drawText(0, self.height() - 5, tr("read only", "lecture seule"))


class SlidePreview(QWidget):
    """Reconstruct the text geometry from OEL's EMU boxes and point sizes."""

    def __init__(self, size, items):
        super().__init__()
        self.size_emu = size
        self.items = items
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        self.setFixedHeight(190)

    def paintEvent(self, event):
        w, h = self.size_emu
        if w <= 0 or h <= 0:
            return
        zoom = min(self.width() / w, self.height() / h)
        painter = QPainter(self)
        painter.translate((self.width() - zoom * w) / 2, (self.height() - zoom * h) / 2)
        frame = QRectF(1, 1, w * zoom - 2, h * zoom - 2)
        painter.setPen(QColor("#eae9e4"))
        painter.setBrush(QColor("#ffffff"))
        painter.drawRect(frame)
        painter.setClipRect(frame)
        for _, text, _, _, box in self.items:
            x, y, cx, cy, size, bold, align, anchor = box
            rect = QRectF(x * zoom, y * zoom, cx * zoom, cy * zoom)
            font = QFont()
            font.setPixelSize(max(5, min(100, round(size * 12700 * zoom))))
            font.setBold(bold)
            painter.setFont(font)
            painter.setPen(QColor(INK))
            horizontal = {"ctr": Qt.AlignHCenter, "r": Qt.AlignRight}.get(align, Qt.AlignLeft)
            vertical = {"ctr": Qt.AlignVCenter, "b": Qt.AlignBottom}.get(anchor, Qt.AlignTop)
            painter.drawText(rect, horizontal | vertical | Qt.TextWordWrap, text)


class InlineParagraph(QTextEdit):
    """Wrap at the page width. Scroll the surrounding document with the caret."""

    def __init__(self, view, text, heading, color):
        super().__init__()
        self.view = view
        self.follow_timer = QTimer(self, singleShot=True, interval=0)
        self.follow_timer.timeout.connect(self.reveal)
        self.setAcceptRichText(False)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        self.setStyleSheet(
            f"QTextEdit {{color:{color}; font-size:{28 if heading else 18}px;"
            f"font-weight:{300 if heading else 400}; padding:8px 0; border:none;"
            "selection-background-color:#7759c5; selection-color:white;}"
        )
        self.document().setDocumentMargin(0)
        self.setPlainText(text)
        self.document().documentLayout().documentSizeChanged.connect(self.fit)
        self.cursorPositionChanged.connect(self.follow)
        self.view.viewport().installEventFilter(self)
        self.fit(self.document().size())

    def fit(self, size):
        self.setFixedHeight(max(48, int(size.height()) + 19))
        self.follow()

    def eventFilter(self, obj, event):
        if event.type() == QEvent.Resize and obj is self.view.viewport():
            self.follow()
        return super().eventFilter(obj, event)

    def follow(self):
        self.follow_timer.start()

    def reveal(self):
        if self.hasFocus():
            point = self.viewport().mapTo(self.view.widget(), self.cursorRect().center())
            self.view.ensureVisible(point.x(), point.y(), 4, 36)


class Reading(QWidget):
    """Reflow body text and slide outlines. No claim of exact page layout."""

    def __init__(self, editor):
        super().__init__()
        self.editor = editor
        self.slide = 0
        self.box = layout(self)
        self.view = None
        self.data = None
        self.is_doc = editor.root.kind == "docx"
        self.inline = {}

    def load(self, data):
        self.data = data
        y = self.view.verticalScrollBar().value() if self.view else 0
        if self.view:
            self.box.removeWidget(self.view)
            self.view.deleteLater()
        self.inline.clear()
        self.view, rows = scroller()
        rows.setContentsMargins(18, 12, 18, 10)
        self.box.addWidget(self.view)
        color = self.editor.color
        if self.is_doc:
            for i, (s, edit, style) in enumerate(data["blocks"]):
                heading = i == 0 or str(style).lower().startswith("heading")
                self.block(
                    rows, s, edit, {"block": i}, tr("Paragraph ", "Paragraphe ") + str(i + 1), heading
                )
            add = button(
                tr("+ paragraph", "+ paragraphe"),
                lambda: self.activate(rows, add, "", len(data["blocks"]), False, True),
                color,
            )
            rows.addWidget(add)
        else:
            slides = data["slides"]
            if not slides:
                rows.addWidget(label(tr("Empty presentation", "Présentation vide")))
                return
            self.slide = min(len(slides) - 1, self.slide)
            bar = layout(horizontal=True)
            for i in [-1, 1]:
                w = button("‹" if i < 0 else "›", lambda d=i: self.turn(d), color, 32)
                w.setFixedWidth(54)
                w.setEnabled(0 <= self.slide + i < len(slides))
                bar.addWidget(w)
                if i == -1:
                    info = label(f"{self.slide + 1}  /  {len(slides)}", 17, MUTED)
                    info.setAlignment(Qt.AlignCenter)
                    bar.addWidget(info, 1)
            rows.addLayout(bar)
            rows.addWidget(SlidePreview(data["size"], slides[self.slide]))
            for i, (idx, s, edit, name, _) in enumerate(slides[self.slide]):
                self.block(rows, s, edit, {"slide": self.slide, "shape": idx}, name, i == 0)
            rows.addWidget(
                button(
                    tr("+ duplicate slide", "+ dupliquer"),
                    lambda: self.editor.root.request("append", slide=self.slide),
                    color,
                )
            )
        QTimer.singleShot(0, self.view, lambda: self.view.verticalScrollBar().setValue(y))

    def turn(self, d):
        self.slide += d
        self.view.verticalScrollBar().setValue(0)
        self.load(self.data)

    def block(self, rows, text, editable, cmd, name, heading):
        content = text or ("+ " + name if editable else tr("Embedded object", "Objet intégré"))
        w = TextBlock(content, self.editor.color if heading else INK, heading, editable)
        if editable and self.is_doc:
            w.clicked.connect(lambda: self.activate(rows, w, text, cmd["block"], heading))
        elif editable:
            w.clicked.connect(lambda: self.editor.start_edit(text, name, cmd))
        rows.addWidget(w)

    def activate(self, rows, block, text, index, heading, append=False):
        field = InlineParagraph(self.view, text, heading, self.editor.color if heading else INK)
        field.setAccessibleName(tr("Paragraph ", "Paragraphe ") + str(index + 1))
        self.inline[index] = (field, text, append)
        rows.replaceWidget(block, field)
        block.hide()
        block.deleteLater()
        field.show()
        rows.activate()
        self.editor.start_inline()
        field.setFocus(Qt.MouseFocusReason)
        if not append and block.tap is not None:
            point = field.viewport().mapFrom(field, block.tap)
            field.setTextCursor(field.cursorForPosition(point))
        field.follow()

    def changes(self):
        edits = []
        for i, (field, original, append) in sorted(self.inline.items()):
            text = field.toPlainText()
            if text != original:
                edits.append({"op": "append" if append else "edit", "block": i, "text": text})
        return edits


class Editor(QWidget):
    def __init__(self, root):
        super().__init__()
        self.root = root
        self.color = TYPES[root.kind][0]
        self.data = {}
        outer = layout(self)
        header = layout(horizontal=True, gap=6)
        self.home = button("‹", root.back, self.color, 34)
        self.home.setFixedWidth(44)
        header.addWidget(self.home)
        self.title = label("", 17)
        header.addWidget(self.title, 1)
        self.badge = label(root.kind.upper(), 13, self.color, 600)
        self.badge.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Preferred)
        self.badge.setFixedWidth(50)
        header.addWidget(self.badge)
        outer.addLayout(header)
        self.status = label("", 13, MUTED)
        self.status.setContentsMargins(14, 0, 5, 6)
        outer.addWidget(self.status)
        self.body = Sheet(self) if root.kind == "xlsx" else Reading(self)
        outer.addWidget(self.body, 1)
        self.entry = QWidget()
        line = layout(self.entry, True, gap=4)
        self.field = None
        if root.kind == "docx":
            line.setContentsMargins(18, 0, 18, 0)
            line.addWidget(button(tr("cancel", "annuler"), self.cancel))
            line.addStretch()
            self.done = button(tr("done", "terminé"), self.confirm, self.color, 18)
            line.addWidget(self.done)
        else:
            self.field = QLineEdit()
            self.field.setMaxLength(32000)
            self.field.setClearButtonEnabled(True)
            self.field.returnPressed.connect(self.confirm)
            line.addWidget(self.field, 1)
            for sym, fn in [("×", self.cancel), ("✓", self.confirm)]:
                btn = button(sym, fn, self.color, 25)
                btn.setFixedWidth(44)
                line.addWidget(btn)
        self.entry.hide()
        outer.addWidget(self.entry)
        self.actions = QWidget()
        bar = layout(self.actions, True, gap=5)
        bar.setContentsMargins(5, 0, 9, 0)
        self.undo = button(tr("undo", "annuler"), lambda: root.request("undo"), size=15)
        self.redo = button(tr("redo", "rétablir"), lambda: root.request("redo"), size=15)
        self.save = button(tr("save a copy", "copie"), root.save_dialog, self.color, 16)
        bar.addWidget(self.undo)
        bar.addWidget(self.redo)
        if isinstance(self.body, Sheet):
            bar.addWidget(button(tr("row", "ligne"), self.body.toggle, self.color))
        bar.addWidget(self.save)
        outer.addWidget(self.actions)

    def load(self, data):
        self.finish_edit()
        self.data = data
        self.title.setText(self.root.name)
        self.undo.setEnabled(data["undo"])
        self.redo.setEnabled(data["redo"])
        for b in (self.undo, self.redo):
            typography(b, 15, INK if b.isEnabled() else "#aaa")
        self.body.load(data)
        self.hint()

    def hint(self):
        text = {
            "docx": tr("Text view · tap a paragraph", "Texte · touchez un paragraphe"),
            "pptx": tr("Text preview · tap below to edit", "Aperçu du texte · modifier ci-dessous"),
            "xlsx": tr("Select a cell or tap a row number", "Touchez une cellule ou un numéro"),
        }[self.root.kind]
        if self.data.get("dirty") and self.root.draft.exists():
            text = tr("Draft saved", "Brouillon enregistré") + "  ·  " + text
        self.status.setText(
            self.status.fontMetrics().elidedText(text, Qt.ElideRight, max(self.width() - 22, 288))
        )

    def start_inline(self):
        self.status.setText(
            tr("Editing · Enter for a new paragraph", "Édition · Entrée pour un paragraphe")
        )
        self.actions.hide()
        self.entry.show()

    def changed(self):
        if self.field is None:
            return bool(self.body.changes())
        return self.field.text() != self.original

    def start_edit(self, text, title, params):
        self.original = text
        self.command = params
        self.status.setText(title)
        self.body.setEnabled(False)
        self.actions.hide()
        self.entry.show()
        self.field.setText(text)
        self.field.setFocus()
        self.field.selectAll()

    def confirm(self):
        if not self.entry.isVisible():
            return
        QApplication.inputMethod().commit()
        if not self.changed():
            self.cancel()
        elif self.field is None:
            edits = self.body.changes()
            if sum(len(e["text"].encode()) for e in edits) > 512000:
                self.root.error(tr("Confirm a smaller edit", "Confirmez une modification plus courte"))
                return
            self.root.request("edit", paragraphs=edits)
        else:
            self.root.request("edit", text=self.field.text(), **self.command)

    def cancel(self):
        if self.field is None:
            self.body.load(self.data)
        self.finish_edit()

    def finish_edit(self):
        self.entry.hide()
        self.body.setEnabled(True)
        self.actions.show()
        self.hint()
