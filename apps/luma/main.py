"""Zorro — a local chat client for ztOS."""

import base64
import json
import os
import sys
from pathlib import Path

if not os.environ.get("ZTOS_APP_ROOT"):
    here = Path(__file__).resolve().parent
    os.environ["ZTOS_APP_ROOT"] = str(here)
    os.environ["ZTOS_MANIFEST"] = '{"id":"ca.ztos.luma","name":"Zorro"}'
    sys.path.insert(0, str(here.parents[1] / "sdk/runtime"))

import ztos
from PySide6.QtCore import (
    QElapsedTimer,
    QFileDevice,
    QIODevice,
    QSaveFile,
    QSize,
    Qt,
    QTimer,
    QUrl,
)
from PySide6.QtGui import QIcon, QPixmap
from PySide6.QtWidgets import (
    QApplication,
    QPushButton,
    QSizePolicy,
    QStackedWidget,
    QWidget,
)

import engine
import photos
import reading
from jobs import Job
from widgets import (
    ACCENT,
    DIM,
    STYLE,
    Composer,
    Icon,
    Markdown,
    Mask,
    action,
    box,
    label,
    scroll,
    tr,
)


class Zorro(QWidget):
    def __init__(self, app):
        super().__init__()
        self.app = app
        self.engine = engine.Engine()
        self.job = None
        self.idle = QTimer(self, singleShot=True, interval=90000)
        self.idle.timeout.connect(self.engine.close)
        self.flush = QTimer(self, singleShot=True, interval=75)
        self.flush.timeout.connect(self.render_answer)
        self.photo_elapsed = QElapsedTimer()
        self.photo_timer = QTimer(self, interval=1000)
        self.photo_timer.timeout.connect(self.photo_progress)
        self.store = engine.data() / "history.json"
        try:
            saved = json.loads(self.store.read_text())
            self.chats = saved["chats"]
            self.model = engine.MODELS[saved["model"]]
        except (OSError, ValueError, KeyError, IndexError, TypeError):
            self.chats = []
            self.model = engine.MODELS[0]
        self.stored_previews = photos.preview_ids(self.chats)
        self.chat = []
        self.source = self.filename = ""
        self.photo = None
        self.nav = QStackedWidget()
        self.home = QWidget()
        self.nav.addWidget(self.home)
        outer = box(self)
        outer.addWidget(self.nav, 1)
        self.notice = label("", 14, ACCENT)
        self.notice.setContentsMargins(16, 4, 16, 5)
        self.notice.setWordWrap(True)
        self.notice.hide()
        outer.addWidget(self.notice)
        body = box(self.home)
        head = box(row=True, gap=3)
        head.setContentsMargins(17, 5, 9, 0)
        head.addWidget(label("zorro", 48, light=True), 1)
        self.history = Icon("history", tr("History", "Historique"), self.show_history)
        self.new = Icon("new", tr("New chat", "Nouvelle discussion"), self.reset)
        head.addWidget(self.history)
        head.addWidget(self.new)
        body.addLayout(head)
        self.models = action("", self.show_models, ACCENT, 14)
        self.models.setMinimumHeight(32)
        modelrow = box(row=True)
        modelrow.setContentsMargins(20, 0, 12, 0)
        modelrow.addWidget(self.models)
        body.addLayout(modelrow)
        self.center = QStackedWidget()
        body.addWidget(self.center, 1)
        self.welcome = QWidget()
        intro = box(self.welcome)
        intro.setContentsMargins(20, 0, 20, 8)
        intro.addStretch(1)
        intro.addWidget(Mask(), 7)
        greeting = label(tr("How can I help?", "Une question ?"), 33, light=True)
        greeting.setAlignment(Qt.AlignCenter)
        intro.addWidget(greeting)
        intro.addStretch(1)
        intro.addWidget(label(tr("GET STARTED", "À ESSAYER"), 12, ACCENT))
        for title, fn in [
            (tr("Edit a photo", "Modifier une photo"), lambda: self.pick(images=True)),
            (tr("Summarize a file", "Résumer un fichier"), lambda: self.pick(summary=True)),
            (
                tr("Translate a passage", "Traduire un texte"),
                lambda: self.prefill(
                    tr("Translate this into French:\n", "Traduis ceci en anglais :\n")
                ),
            ),
            (
                tr("Draft a message", "Rédiger un message"),
                lambda: self.prefill(
                    tr("Write a short message about ", "Rédige un court message sur ")
                ),
            ),
        ]:
            intro.addWidget(action(title, fn, size=21))
        intro.addStretch(1)
        self.center.addWidget(self.welcome)
        self.view, self.rows = scroll()
        self.rows.setContentsMargins(18, 8, 18, 12)
        self.center.addWidget(self.view)
        self.filebar = QWidget()
        fileline = box(self.filebar, True)
        fileline.setContentsMargins(14, 0, 8, 0)
        self.filelabel = action("", self.preview, ACCENT, 15)
        fileline.addWidget(self.filelabel, 1)
        self.detach = Icon("close", tr("Detach", "Détacher"), self.remove_file)
        fileline.addWidget(self.detach)
        self.filebar.hide()
        body.addWidget(self.filebar)
        self.status = label("", 14, DIM)
        self.status.setContentsMargins(18, 3, 10, 6)
        self.status.hide()
        body.addWidget(self.status)
        footer = box(row=True, gap=3)
        footer.setContentsMargins(5, 4, 5, 10)
        self.attach = Icon("attach", tr("Attach", "Joindre"), self.pick)
        self.input = Composer()
        self.input.submit.connect(self.ask)
        self.send = Icon("send", tr("Send", "Envoyer"), self.send_or_stop, ACCENT)
        footer.addWidget(self.attach)
        footer.addWidget(self.input, 1)
        footer.addWidget(self.send)
        body.addLayout(footer)
        self.update_model()
        app.qt.aboutToQuit.connect(self.shutdown)

    def save(self):
        try:
            self.store.parent.mkdir(exist_ok=True, parents=True, mode=0o700)
            raw = json.dumps(
                {"model": engine.MODELS.index(self.model), "chats": self.chats}, ensure_ascii=False
            ).encode()
            f = QSaveFile(str(self.store))
            if (
                not f.open(QIODevice.WriteOnly)
                or not f.setPermissions(QFileDevice.ReadOwner | QFileDevice.WriteOwner)
                or f.write(raw) != len(raw)
                or not f.commit()
            ):
                raise OSError(f.errorString())
            referenced = photos.preview_ids(self.chats)
            for key in self.stored_previews - referenced:
                photos.preview_path(key).unlink(missing_ok=True)
            self.stored_previews = referenced
        except OSError as e:
            self.tell(str(e))

    def tell(self, text=""):
        self.notice.setText(text[:250])
        self.notice.setVisible(bool(text))

    def update_model(self):
        ready = engine.ready(self.model)
        state = tr("offline", "hors ligne") if ready else tr("get model", "télécharger")
        self.models.setText(f"{self.model.title}   ·   {state}   ˅")

    def show_home(self):
        old = self.nav.currentWidget()
        if old is not self.home:
            self.nav.setCurrentWidget(self.home)
            self.nav.removeWidget(old)
            old.deleteLater()
        self.tell()

    def panel(self, title):
        self.input.clearFocus()
        self.show_home()
        page = QWidget()
        layout = box(page)
        head = box(row=True, gap=8)
        head.setContentsMargins(8, 12, 16, 10)
        head.addWidget(Icon("back", tr("Back", "Retour"), self.show_home))
        head.addWidget(label(title, 36, light=True), 1)
        layout.addLayout(head)
        view, rows = scroll()
        rows.setContentsMargins(20, 2, 20, 16)
        layout.addWidget(view)
        self.nav.addWidget(page)
        self.nav.setCurrentWidget(page)
        return rows

    def show_models(self):
        rows = self.panel(tr("models", "modèles"))
        info = label(
            tr(
                "Chat runs on this device. Only model downloads use the internet.",
                "Les réponses sont générées ici. Seul le téléchargement utilise Internet.",
            ),
            16,
            DIM,
        )
        info.setWordWrap(True)
        rows.addWidget(info)
        for model in engine.MODELS:
            ready = engine.ready(model)
            rows.addSpacing(24)
            rows.addWidget(label(model.title, 26, light=True))
            total = sum(part.size for part in engine.parts(model))
            size = f"{total / 1e9:.2f} GB" if total > 1e9 else "731 MB"
            license_name = "Apache 2.0" if model == engine.MODELS[1] else "LFM Open License 1.0"
            if model == engine.VISION:
                rows.addWidget(label(tr("Photos and text", "Photos et texte"), 15, ACCENT))
            rows.addWidget(label(size + "  ·  Q4_K_M  ·  " + license_name, 13, DIM))
            title = tr("Use model", "Choisir") if ready else tr("Download", "Télécharger")
            if ready and model == self.model:
                title = tr("Selected", "Sélectionné")
            rows.addWidget(action(title, lambda m=model: self.choose(m), ACCENT))

    def choose(self, model):
        self.show_home()
        if engine.ready(model):
            self.selected(model)
        else:
            self.status.setText(tr("Connecting…", "Connexion…"))
            self.run(
                "download",
                lambda j: engine.prepare(model, j.progress.emit, j.stop),
                lambda _: self.selected(model),
            )

    def selected(self, model):
        if model != engine.VISION and self.photo is not None:
            self.remove_file()
        self.model = model
        self.update_model()
        self.save()
        self.engine.close()

    def show_history(self):
        rows = self.panel(tr("history", "historique"))
        rows.addWidget(
            label(
                tr("Saved on this device · last 20 chats", "Sur cet appareil · 20 discussions"),
                14,
                DIM,
            )
        )
        if not self.chats:
            rows.addWidget(label(tr("No saved chats yet.", "Aucune discussion.")))
        for chat in self.chats:
            row = box(row=True)
            title = " ".join(chat[0]["q"].split())
            row.addWidget(
                action(
                    title[:25] + ("…" if len(title) > 25 else ""),
                    lambda c=chat: self.reset(c),
                    size=17,
                ),
                1,
            )
            row.addWidget(
                Icon("close", tr("Delete", "Effacer"), lambda c=chat: self.forget(c), DIM)
            )
            rows.addLayout(row)

    def forget(self, chat):
        def confirm(i):
            if i == 0:
                self.chats = [c for c in self.chats if c is not chat]
                if self.chat is chat:
                    self.reset()
                self.save()
                self.show_history()

        ztos.message(
            tr("Delete chat?", "Effacer ?"),
            chat[0]["q"][:60],
            [tr("delete", "effacer"), tr("cancel", "annuler")],
            confirm,
        )

    def pick(self, directory=None, summary=False, images=False):
        folder = directory or Path.home()
        if directory is None and images and photos.pictures().is_dir():
            folder = photos.pictures()
        allowed = reading.IMAGES if images else reading.SUPPORTED
        try:
            files = sorted(
                (
                    p
                    for p in folder.iterdir()
                    if not p.name.startswith(".")
                    and (p.is_dir() or p.suffix[1:].lower() in allowed)
                ),
                key=lambda p: (not p.is_dir(), p.name.casefold()),
            )
        except OSError as e:
            self.tell(str(e))
            return
        rows = self.panel("photos" if images else tr("attach", "joindre"))
        rows.addWidget(label(str(folder)[-38:], 14, DIM))
        if folder != folder.parent:
            rows.addWidget(
                action(
                    "↑  " + tr("Parent folder", "Dossier parent"),
                    lambda: self.pick(folder.parent, summary, images),
                    ACCENT,
                )
            )
        for p in files:
            name = p.name if len(p.name) <= 28 else p.name[:18] + "…" + p.name[-9:]
            if p.is_dir():
                rows.addWidget(
                    action("›  " + name, lambda f=p: self.pick(f, summary, images), ACCENT, 17)
                )
            else:
                rows.addWidget(action(name, lambda f=p: self.read(f, summary), size=17))

    def open_photo(self, path, image):
        self.show_home()
        page = photos.PhotoPage(self, path, image)
        self.nav.addWidget(page)
        self.nav.setCurrentWidget(page)

    def attach_photo(self, path, image):
        self.show_home()
        self.source = ""
        self.photo = (path, image)
        self.filename = path.name
        self.filelabel.setText(
            "›  "
            + self.filelabel.fontMetrics()
            .elidedText(self.filename, Qt.ElideMiddle, self.width() - 98)
            .replace("&", "&&")
        )
        self.filebar.show()
        if engine.ready(engine.VISION):
            if self.model != engine.VISION:
                self.selected(engine.VISION)
            self.input.setFocus()
        else:
            self.show_models()
            self.tell(
                tr("Choose LFM2.5-VL to ask about photos.", "Choisissez LFM2.5-VL pour les photos.")
            )

    def read(self, path, summary=False, ocr=False):
        self.show_home()
        self.status.setText(tr("Reading…", "Lecture…"))
        if path.suffix[1:].lower() in reading.IMAGES and not ocr:
            self.run(
                "photo", lambda _: photos.load(path), lambda image: self.open_photo(path, image)
            )
            return

        def loaded(text):
            self.photo = None
            self.source = text
            self.filename = path.name
            prefix = "OCR · " if path.suffix[1:].lower() in reading.IMAGES else ""
            self.filelabel.setText(
                "›  "
                + self.filelabel.fontMetrics()
                .elidedText(prefix + path.name, Qt.ElideMiddle, self.width() - 98)
                .replace("&", "&&")
            )
            self.filebar.show()
            if summary:
                self.prefill(
                    tr(
                        "Summarize the main points of this file.",
                        "Résume les points clés du fichier.",
                    )
                )

        self.run("read", lambda _: reading.read_file(path), loaded)

    def preview(self):
        if self.photo is not None:
            self.open_photo(*self.photo)
            return
        question = self.input.toPlainText().strip()
        rows = self.panel(tr("source", "source"))
        for text, size, color in [
            (self.filename, 20, ACCENT),
            (
                tr(
                    "Text for your current question. Change your question to select different excerpts.",
                    "Extraits pour la question en cours. Modifiez la question pour changer les extraits.",
                ),
                15,
                DIM,
            ),
            (reading.context_for(self.source, question), 17, "#f6f8ff"),
        ]:
            w = label(text, size, color)
            w.setWordWrap(True)
            w.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
            rows.addWidget(w)
            rows.addSpacing(14)

    def remove_file(self):
        self.photo = None
        self.source = self.filename = ""
        self.filebar.hide()

    def prefill(self, text):
        self.input.setPlainText(text)
        cursor = self.input.textCursor()
        cursor.movePosition(cursor.MoveOperation.End)
        self.input.setTextCursor(cursor)
        self.input.setFocus()

    def reset(self, chat=None):
        self.show_home()
        self.input.clear()
        self.input.clearFocus()
        self.remove_file()
        while self.rows.count():
            w = self.rows.takeAt(0).widget()
            w.hide()
            w.deleteLater()
        self.chat = chat or []
        self.center.setCurrentWidget(self.view if self.chat else self.welcome)
        for item in self.chat:
            self.turn(item)
        self.bottom()

    def bottom(self):
        bar = self.view.verticalScrollBar()
        QTimer.singleShot(0, lambda: bar.setValue(bar.maximum()))

    def view_sent(self, pixmap, name):
        self.input.clearFocus()
        self.show_home()
        page = QWidget()
        layout = box(page)
        head = box(row=True)
        head.addWidget(Icon("back", tr("Back", "Retour"), self.show_home))
        title = label("", 16)
        title.setText(title.fontMetrics().elidedText(name, Qt.ElideMiddle, self.width() - 70))
        head.addWidget(title, 1)
        layout.addLayout(head)
        image = photos.Preview(pixmap.toImage())
        layout.addWidget(image, 1)
        self.nav.addWidget(page)
        self.nav.setCurrentWidget(page)

    def turn(self, item, jpeg=None):
        group = QWidget()
        layout = box(group)
        question = label(item["q"], 17)
        question.setWordWrap(True)
        question.setStyleSheet("background:#792133; padding:10px; font-size:17px")
        question.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        pixmap = QPixmap()
        if jpeg:
            pixmap.loadFromData(jpeg, "JPEG")
        elif item.get("preview") in self.stored_previews:
            pixmap.load(str(photos.preview_path(item["preview"])), "JPEG")
        if not pixmap.isNull():
            thumb = QPushButton()
            thumb.setObjectName("sentPhoto")
            thumb.setAccessibleName(tr("View photo", "Voir la photo") + " " + item["file"])
            size = pixmap.size().scaled(218, 157, Qt.KeepAspectRatio)
            thumb.setIcon(QIcon(pixmap))
            thumb.setIconSize(size)
            thumb.setFixedSize(size.expandedTo(QSize(44, 44)))
            thumb.clicked.connect(lambda: self.view_sent(pixmap, item["file"]))
            layout.addWidget(thumb, 0, Qt.AlignRight)
        elif item.get("file"):
            name = label(item["file"], 13, DIM)
            name.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
            name.setWordWrap(True)
            layout.addWidget(name)
        layout.addWidget(question)
        row = box(row=True)
        row.addWidget(label("zorro", 21, ACCENT, True), 1)
        row.addWidget(
            Icon(
                "copy",
                tr("Copy reply", "Copier"),
                lambda: QApplication.clipboard().setText(item["a"]),
                DIM,
            )
        )
        layout.addLayout(row)
        answer = Markdown()
        layout.addWidget(answer)
        layout.addSpacing(19)
        self.rows.addWidget(group)
        answer.render_text(item["a"])
        return answer

    def ask(self):
        if self.job:
            return
        text = self.input.toPlainText().strip()
        if not text:
            self.input.setFocus()
            return
        if self.photo is not None and self.model != engine.VISION:
            self.show_models()
            self.tell(
                tr(
                    "Choose LFM2.5-VL or detach the photo.",
                    "Choisissez LFM2.5-VL ou détachez la photo.",
                )
            )
            return
        if not engine.ready(self.model):
            self.show_models()
            return
        try:
            context = reading.messages(self.chat, text, self.source, photo=self.photo is not None)
            self.sent_jpeg = photos.chat_jpeg(self.photo[1]) if self.photo is not None else None
        except ValueError as e:
            self.tell(str(e))
            return
        self.input.clearFocus()
        self.input.clear()
        self.center.setCurrentWidget(self.view)
        self.current = {"q": text, "file": self.filename, "a": ""}
        self.answer = self.turn(self.current, self.sent_jpeg)
        self.bottom()

        def generate(job):
            if self.sent_jpeg:
                context[-1]["content"] = [
                    {
                        "type": "image_url",
                        "image_url": {
                            "url": "data:image/jpeg;base64,"
                            + base64.b64encode(self.sent_jpeg).decode("ascii")
                        },
                    },
                    {"type": "text", "text": text},
                ]
            for token in self.engine.reply(self.model, context, job.stop, job.progress.emit):
                if job.stop.is_set():
                    break
                job.chunk.emit(token)

        self.status.setText(tr("Thinking…", "Réflexion…"))
        if self.photo is not None:
            self.photo_elapsed.start()
            self.photo_timer.start()
            self.photo_progress()
        self.run("reply", generate, self.complete)

    def photo_progress(self):
        seconds = self.photo_elapsed.elapsed() // 1000
        self.status.setText(
            tr("Reading photo · may take a minute", "Analyse de la photo · environ 1 min")
            + f" · {seconds} s"
        )

    def on_chunk(self, chunk):
        self.photo_timer.stop()
        self.status.hide()
        self.current["a"] += chunk
        if not self.flush.isActive():
            self.flush.start()

    def render_answer(self):
        bar = self.view.verticalScrollBar()
        at_end = bar.maximum() - bar.value() < 55
        self.answer.render_text(self.current["a"])
        if at_end:
            self.bottom()

    def complete(self, _):
        self.flush.stop()
        self.render_answer()
        if self.current["a"].strip():
            if self.sent_jpeg:
                try:
                    self.current["preview"] = photos.store_preview(self.sent_jpeg)
                except OSError as error:
                    self.tell(str(error))
            self.chat.append(self.current)
            self.chats = [self.chat] + [c for c in self.chats if c is not self.chat][:19]
            self.save()
        else:
            self.rows.takeAt(self.rows.count() - 1).widget().deleteLater()
            if not self.chat:
                self.center.setCurrentWidget(self.welcome)
            self.input.setPlainText(self.current["q"])
            self.tell(tr("Empty response. Try again.", "Réponse vide. Réessayez."))

        self.sent_jpeg = None

    def run(self, kind, work, success):
        self.tell()
        self.idle.stop()
        self.kind, self.success = kind, success
        job = self.job = Job(work)
        if not self.photo_timer.isActive():
            job.progress.connect(self.status.setText)
        job.chunk.connect(self.on_chunk)
        job.finished.connect(self.finish)
        self.busy(True)
        job.start()

    def busy(self, yes):
        for control in (
            self.history,
            self.new,
            self.attach,
            self.detach,
            self.models,
            self.input,
            self.welcome,
            self.filelabel,
        ):
            control.setEnabled(not yes)
        self.send.glyph = "stop" if yes else "send"
        self.send.setAccessibleName(tr("Stop", "Arrêter") if yes else tr("Send", "Envoyer"))
        self.send.update()
        self.status.setVisible(yes)

    def send_or_stop(self):
        if not self.job:
            self.ask()
            return
        self.job.stop.set()
        self.photo_timer.stop()
        self.status.setText(tr("Stopping…", "Arrêt…"))
        self.status.show()
        if self.kind == "reply" and self.engine.process:
            self.engine.process.terminate()

    def finish(self):
        self.photo_timer.stop()
        job, self.job = self.job, None
        self.busy(False)
        if job.stop.is_set() or job.error:
            if self.kind == "reply":
                self.engine.close()
                self.complete(None)
            elif self.kind in ("cutout", "export"):
                self.success(None)
            self.tell(tr("Stopped", "Arrêté") if job.stop.is_set() else job.error)
        else:
            self.success(job.value)
        self.success = None
        job.deleteLater()
        self.idle.start()

    def back(self):
        if isinstance(self.nav.currentWidget(), photos.PhotoPage):
            self.nav.currentWidget().exit()
        elif self.nav.currentWidget() != self.home:
            self.show_home()
        elif self.input.hasFocus():
            self.input.clearFocus()
        elif self.job:
            self.send_or_stop()
        elif self.chat or self.source or self.photo is not None:
            self.reset()
        else:
            return False
        return True

    def shutdown(self):
        if self.job:
            self.send_or_stop()
            self.job.wait()
        self.engine.close()


def main():
    if sys.argv[1:2] == ["--gallery"]:
        from gallery import Gallery

        os.environ["ZTOS_MANIFEST"] = json.dumps({"id": "ca.ztos.gallery", "name": "Gallery"})
        app = ztos.App()
        app.qt.setStyleSheet(STYLE)
        path = None
        if len(sys.argv) > 2:
            path = Path(QUrl(sys.argv[2]).toLocalFile() or sys.argv[2])
        return app.run(Gallery(app, path))
    app = ztos.App()
    app.qt.setStyleSheet(STYLE)
    window = Zorro(app)
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        path = Path(QUrl(sys.argv[1]).toLocalFile() or sys.argv[1])
        if path.suffix[1:].lower() in reading.IMAGES:
            QTimer.singleShot(0, lambda: window.read(path))
    return app.run(window)


if __name__ == "__main__":
    sys.exit(main())
