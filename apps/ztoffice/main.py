"""Bureau · offline Office files for the ztOS SDK."""

import json
import os
import sys
import uuid
from pathlib import Path

if not os.environ.get("ZTOS_APP_ROOT"):
    here = Path(__file__).resolve().parent
    os.environ["ZTOS_APP_ROOT"] = str(here)
    os.environ["ZTOS_MANIFEST"] = '{"id":"ca.outilsenligne.office","name":"Bureau"}'
    sys.path.insert(0, str(here.parent.parent / "sdk/runtime"))

import ztos
from PySide6.QtCore import QEvent, QIODevice, QSaveFile, QTimer, QUrl
from PySide6.QtWidgets import QStackedWidget, QWidget

from ui.backend import Engine, state
from ui.editor import Editor, Sheet
from ui.hub import Hub, Picker, documents
from ui.style import FR, ACCENT, STYLE, TYPES, button, label, layout, tr


class Office(QWidget):
    def __init__(self, app):
        super().__init__()
        self.app = app
        self.engine = self.editor = self.picker = None
        self.history_path = state() / "library.json"
        try:
            self.history = json.loads(self.history_path.read_text())
        except (OSError, ValueError):
            self.history = {"recent": [], "pinned": []}
        box = layout(self)
        self.stack = QStackedWidget()
        self.hub = Hub(self)
        self.stack.addWidget(self.hub)
        box.addWidget(self.stack, 1)
        self.banner = QWidget()
        msg = layout(self.banner, True, 8, 6)
        self.message = label("", 14, ACCENT)
        self.message.setWordWrap(True)
        msg.addWidget(self.message, 1)
        msg.addWidget(button("OK", self.banner.hide))
        box.addWidget(self.banner)
        self.banner.hide()
        self.app.window.installEventFilter(self)
        self.app.qt.aboutToQuit.connect(self.shutdown)

    def eventFilter(self, obj, e):
        if (
            obj is self.app.window
            and e.type() == QEvent.Close
            and self.engine
            and not os.getenv("ZTOS_SHOT")
        ):
            if (
                self.editor
                and not self.engine.pending
                and not self.editor.data["dirty"]
                and not self.editor.entry.isVisible()
            ):
                return False
            e.ignore()
            self.back()
            return True
        return False

    def history_update(self):
        fp = QSaveFile(str(self.history_path))
        raw = json.dumps(self.history, ensure_ascii=False).encode()
        if not fp.open(QIODevice.WriteOnly) or fp.write(raw) != len(raw) or not fp.commit():
            self.error(fp.errorString())

    def recent(self, path):
        items = self.history["recent"]
        self.history["recent"] = [str(path)] + [x for x in items if x != str(path)][:15]
        self.history_update()

    def pin(self, path):
        items = self.history["pinned"]
        if path in items:
            items.remove(path)
        else:
            items.insert(0, path)
        self.history_update()
        self.hub.refresh()

    def new(self):
        self.panel(Picker(self))

    def browse(self, folder=None):
        self.panel(Picker(self, folder or documents()))

    def save_dialog(self):
        folder = self.path.parent if self.path else documents()
        name = self.name if not self.path else self.path.stem + tr(" copy", " copie") + "." + self.kind
        self.panel(Picker(self, folder, name))

    def panel(self, picker):
        self.banner.hide()
        self.picker = picker
        self.stack.addWidget(picker)
        self.stack.setCurrentWidget(picker)

    def resume(self):
        self.banner.hide()
        if self.picker:
            self.stack.removeWidget(self.picker)
            self.picker.deleteLater()
            self.picker = None
        self.stack.setCurrentWidget(self.editor or self.hub)

    def load(self, path=None, kind=None, sample=False, recovery=False):
        if self.engine:
            return
        self.kind = kind or path.suffix[1:].lower()
        if self.kind not in TYPES:
            return self.error(
                tr("Open a DOCX, XLSX or PPTX file.", "Choisissez un fichier DOCX, XLSX ou PPTX.")
            )
        self.recovery = path if recovery else None
        self.path = None if recovery else path
        self.name = (
            self.path.name if self.path else TYPES[self.kind][2 if sample else 1] + "." + self.kind
        )
        self.draft = state() / (uuid.uuid4().hex[:12] + ".draft." + self.kind)
        self.engine = Engine(self)
        self.engine.result.connect(self.result)
        self.engine.failed.connect(self.failed)
        try:
            self.engine.start()
            self.request(
                "open",
                kind=self.kind,
                path=str(path) if path else None,
                sample=sample,
                draft=str(self.draft),
                fr=FR,
                recovery=recovery,
            )
        except OSError as e:
            self.failed(str(e))

    def request(self, op, **args):
        if self.engine.pending:
            return
        self.banner.hide()
        if self.editor and isinstance(self.editor.body, Sheet):
            args.setdefault("sheet", self.editor.body.sheet)
        self.op = op
        self.args = args
        self.stack.setEnabled(False)
        self.engine.send(op, **args)

    def result(self, data):
        self.stack.setEnabled(True)
        if self.op == "open":
            self.editor = Editor(self)
            self.stack.addWidget(self.editor)
            if self.path:
                self.recent(self.path)
        if self.op == "save":
            self.path = Path(self.args["path"])
            self.name = self.path.name
            self.recent(self.path)
        if self.recovery and (self.op == "save" or self.draft.is_file()):
            try:
                self.recovery.unlink(missing_ok=True)
                self.recovery = None
            except OSError as e:
                self.error(str(e))
        self.resume()
        if self.op == "append" and self.kind == "pptx":
            self.editor.body.slide = len(data["slides"]) - 1
        self.editor.load(data)
        if self.op == "save":
            self.editor.status.setText(tr("Saved to ", "Copie enregistrée dans ") + str(self.path))

    def failed(self, reason):
        self.stack.setEnabled(True)
        if not self.editor or self.engine.stopped:
            self.exit_file()
        self.error(reason)

    def error(self, text):
        self.message.setText(text[:260])
        self.banner.show()

    def shutdown(self):
        if self.engine:
            self.engine.stop()
            self.engine.deleteLater()
            self.engine = None

    def exit_file(self):
        self.shutdown()
        if self.editor:
            self.stack.removeWidget(self.editor)
            self.editor.deleteLater()
            self.editor = None
        self.resume()
        self.hub.refresh()

    def back(self):
        if self.engine and self.engine.pending:
            return True
        if self.banner.isVisible():
            self.banner.hide()
        elif self.picker:
            self.resume()
        elif self.editor:
            if self.editor.entry.isVisible():
                if self.editor.changed():
                    ztos.message(
                        tr("Apply edit?", "Appliquer la modification ?"),
                        self.name,
                        [tr("apply", "oui"), tr("discard", "jeter"), tr("cancel", "annuler")],
                        lambda i: (
                            self.editor.confirm() if i == 0 else self.editor.cancel() if i == 1 else None
                        ),
                    )
                else:
                    self.editor.cancel()
            elif isinstance(self.editor.body, Sheet) and self.editor.body.pages.currentIndex() == 1:
                self.editor.body.toggle()
            elif self.editor.data["dirty"]:

                def decision(choice):
                    if choice == 0:
                        self.save_dialog()
                    elif choice == 1:
                        try:
                            self.draft.unlink(missing_ok=True)
                            if self.recovery:
                                self.recovery.unlink(missing_ok=True)
                        except OSError as e:
                            self.error(str(e))
                            return
                        self.exit_file()

                ztos.message(
                    tr("Save a copy?", "Enregistrer une copie ?"),
                    self.name,
                    [tr("save", "copie"), tr("discard", "jeter"), tr("cancel", "annuler")],
                    decision,
                )
            else:
                self.exit_file()
        else:
            return False
        return True


def main():
    app = ztos.App()
    app.qt.setStyleSheet(STYLE)
    root = Office(app)
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        arg = sys.argv[1]
        path = Path(QUrl(arg).toLocalFile() if arg.startswith("file:") else arg).absolute()
        QTimer.singleShot(0, lambda: root.load(path))
    return app.run(root)


if __name__ == "__main__":
    sys.exit(main())
