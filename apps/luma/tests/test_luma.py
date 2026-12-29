import hashlib
import io
import json
import os
import tempfile
import threading
import time
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

os.environ.update(QT_QPA_PLATFORM="offscreen", LUMA_LANG="en")
from PySide6.QtCore import QPoint, Qt
from PySide6.QtGui import QImage
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QPushButton

import engine
import reading
from main import STYLE, Zorro, photos, ztos
from widgets import Markdown


class Attachments(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)

    def test_untrusted_input(self):
        for name, data in (("empty.txt", b" "), ("bin.md", b"xyz\0"), ("app.bin", b"text")):
            file = self.path / name
            file.write_bytes(data)
            with self.assertRaises(ValueError):
                reading.read_file(file)

    def test_office(self):
        cases = {
            "docx": ({"word/document.xml": "<p><r><t>Mar</t><t>tin</t></r></p>"}, "Martin"),
            "pptx": ({"ppt/slides/slide1.xml": "<p><t>Heading</t></p>"}, "Slide 1\nHeading"),
            "xlsx": (
                {
                    "xl/sharedStrings.xml": "<si><t>Title</t></si>",
                    "xl/worksheets/sheet1.xml": '<row><c r="A1" t="s"><v>0</v></c><c r="B1"><v>27</v></c></row>',
                },
                "Sheet 1\nA1=Title | B1=27",
            ),
        }
        for kind, (items, expected) in cases.items():
            path = self.path / f"test.{kind}"
            with zipfile.ZipFile(path, "w") as package:
                for name, xml in items.items():
                    package.writestr(name, '<doc xmlns="urn:office">' + xml + "</doc>")
            self.assertEqual(reading.read_file(path), expected)

    def test_context(self):
        source = "a detail " * 1500 + "The identifier is CLUB815." + "notes " * 2700
        history = [{"q": "test", "a": "fruit"}] * 8
        context = reading.messages(history, "What is the identifier?", source)
        self.assertIn("CLUB815", context[-1]["content"])
        self.assertLessEqual(sum(len(x["content"].encode()) for x in context[1:]), 3100)
        self.assertLessEqual(len(context), 14)
        with self.assertRaises(ValueError):
            reading.messages([], "漢" * 1100)

    def test_stream(self):
        class Response(io.BytesIO):
            status = 200

        chunk = b'data: {"choices":[{"delta":{"content":"Hey"}}]}\n\n'
        self.assertEqual(list(engine.stream(Response(chunk + b"data: [DONE]\n"))), ["Hey"])
        with self.assertRaises(ConnectionError):
            list(engine.stream(Response(chunk)))

    def test_download_integrity(self):
        model = engine.Model(
            "test", 3, "owner/test", "model.gguf", hashlib.sha256(b"abc").hexdigest()
        )
        with patch.object(engine, "data", return_value=self.path):
            with patch("urllib.request.urlopen", return_value=io.BytesIO(b"bad")):
                with self.assertRaises(ValueError):
                    engine.download(model, print, threading.Event())
                self.assertFalse(model.path().exists())
            with patch("urllib.request.urlopen", return_value=io.BytesIO(b"abc")):
                engine.download(model, print, threading.Event())
                self.assertEqual(model.path().read_bytes(), b"abc")


class Phone(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = ztos.App([])
        cls.app.qt.setStyleSheet(STYLE)

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name)
        cache = patch.dict(os.environ, XDG_CACHE_HOME=str(self.path / "cache"))
        cache.start()
        self.addCleanup(cache.stop)
        self.mock = patch.object(engine, "data", return_value=self.path)
        self.mock.start()
        self.addCleanup(self.mock.stop)
        self.ui = Zorro(self.app)
        self.addCleanup(self.ui.shutdown)
        self.ui.resize(360, 640)
        self.ui.show()
        self.addCleanup(self.ui.close)
        self.app.qt.processEvents()

    def wait(self, window=None):
        window = window or self.ui
        deadline = time.monotonic() + 8
        while window.job and time.monotonic() < deadline:
            self.app.qt.processEvents()
            time.sleep(0.012)
        self.app.qt.processEvents()
        self.assertIsNone(window.job)

    def test_blank_prompt_and_setup(self):
        self.ui.ask()
        self.assertIsNone(self.ui.job)
        self.ui.prefill("Hello")
        self.ui.ask()
        self.assertIsNot(self.ui.nav.currentWidget(), self.ui.home)
        self.ui.back()
        self.assertEqual(self.ui.input.toPlainText(), "Hello")

    def test_markdown(self):
        text = Markdown()
        text.resize(215, 200)
        text.show()
        self.addCleanup(text.close)
        text.render_text("**Test**\n\n- A\n- B\n\n```\n" + "code " * 20 + "\n```")
        self.app.qt.processEvents()
        self.assertIn("Test", text.toPlainText())
        self.assertNotIn("**", text.toPlainText())
        self.assertEqual(text.horizontalScrollBar().maximum(), 0)
        self.assertIsNone(text.document().loadResource(2, "file:///tmp/test"))

    def test_attach_ask_preview_history(self):
        w = self.ui
        w.model.path().parent.mkdir()
        self.install(w.model)
        path = self.path / "news.txt"
        path.write_text("private file words")
        w.read(path, True)
        self.wait()
        self.assertEqual(w.filename, "news.txt")
        w.preview()
        w.back()
        context = []

        def reply(model, messages, stop, status):
            context.extend(messages)
            yield "A **bold**"
            yield " reply."

        with patch.object(w.engine, "reply", reply):
            QTest.mouseClick(w.send, Qt.LeftButton)
            self.wait()
        self.assertIn("private file words", context[-1]["content"])
        self.assertNotIn("private file words", w.store.read_text())
        self.assertEqual(w.store.stat().st_mode & 0o777, 0o600)
        self.assertEqual(w.answer.toPlainText(), "A bold reply.")
        self.assertEqual(json.loads(w.store.read_text())["chats"][0][0]["file"], "news.txt")
        w.reset()
        w.reset(w.chats[0])
        self.assertFalse(w.source)
        self.assertEqual(w.rows.count(), 1)

    def install(self, part):
        with part.path().open("wb") as out:
            out.truncate(part.size)

    def sample(self):
        image = QImage(40, 30, QImage.Format_ARGB32)
        image.fill(Qt.red)
        image.setPixelColor(10, 10, Qt.transparent)
        path = self.path / "original.png"
        self.assertTrue(image.save(str(path)))
        return path

    def test_photo_edit_save(self):
        path = self.sample()
        original = path.read_bytes()
        w = self.ui
        w.read(path)
        self.wait()
        page = w.nav.currentWidget()
        self.assertIsInstance(page, photos.PhotoPage)
        self.assertFalse(page.save.isEnabled())
        page.buttons[0].click()
        page.buttons[2].click()
        edited = page.preview.image
        self.assertEqual((edited.width(), edited.height()), (30, 40))
        self.assertEqual(edited.pixelColor(19, 10).alpha(), 0)
        self.assertTrue(edited.allGray())
        with patch("photos.QStandardPaths") as dirs:
            dirs.writableLocation.return_value = str(self.path)
            page.save.click()
            self.wait()
        saved = self.path / "Zorro" / "original-zorro.png"
        self.assertEqual(photos.load(saved).size(), edited.size())
        self.assertNotEqual(photos.save_copy(edited, path, saved.parent), saved)
        self.assertEqual(path.read_bytes(), original)
        page.reset()
        self.assertEqual(page.preview.image.width(), 40)
        w.back()
        self.assertIs(w.nav.currentWidget(), w.home)

    def test_photo_question(self):
        path = self.sample()
        w = self.ui
        engine.VISION.path().parent.mkdir()
        self.install(engine.VISION)
        engine.PROJECTOR.path().touch()
        self.assertFalse(engine.ready(engine.VISION))
        w.attach_photo(path, photos.load(path))
        self.assertIsNot(w.nav.currentWidget(), w.home)
        self.install(engine.PROJECTOR)
        w.choose(engine.VISION)
        w.prefill("What color?")
        context = []

        def reply(model, messages, stop, status):
            context.extend(messages)
            yield "Red."

        with patch.object(w.engine, "reply", reply):
            w.ask()
            self.wait()
        image, question = context[-1]["content"]
        self.assertTrue(image["image_url"]["url"].startswith("data:image/jpeg;base64,"))
        self.assertEqual(question["text"], "What color?")
        self.assertFalse(w.photo_timer.isActive())
        self.assertNotIn("base64", w.store.read_text())
        self.assertIn(path.name, w.store.read_text())
        w.selected(engine.MODELS[0])
        self.assertIsNone(w.photo)

        key = w.chats[0][0]["preview"]
        preview = photos.preview_path(key)
        self.assertTrue(preview.is_file())
        self.assertEqual(preview.stat().st_mode & 0o777, 0o600)
        self.assertEqual(photos.store_preview(preview.read_bytes()), key)
        path.unlink()
        w.reset(w.chats[0])
        self.app.qt.processEvents()
        thumb = w.rows.itemAt(0).widget().findChild(QPushButton, "sentPhoto")
        self.assertIsNotNone(thumb)
        QTest.mouseClick(thumb, Qt.LeftButton)
        self.assertIsInstance(w.nav.currentWidget().findChild(photos.Preview), photos.Preview)
        w.back()
        self.assertIs(w.nav.currentWidget(), w.home)
        w.chats = []
        w.save()
        self.assertFalse(preview.exists())

    @staticmethod
    def subjects():
        mask = bytearray(320 * 320)
        for y in range(50, 270):
            for x in (30, 200):
                mask[y * 320 + x : y * 320 + x + 90] = bytes([255]) * 90
        return bytes(mask)

    def test_press_selects_only_one_subject(self):
        mask = self.subjects()
        left = photos.select_subject(mask, (0.2, 0.5))
        right = photos.select_subject(mask, (0.8, 0.5))
        self.assertEqual(left.pixelColor(70, 160).red(), 255)
        self.assertEqual(left.pixelColor(240, 160).red(), 0)
        self.assertEqual(right.pixelColor(70, 160).red(), 0)
        self.assertEqual(right.pixelColor(240, 160).red(), 255)
        with self.assertRaises(ValueError):
            photos.select_subject(mask, (0.5, 0.5))

    def test_gallery_hold_drag_save(self):
        from gallery import Gallery

        source = self.sample()
        original = source.read_bytes()
        with patch.object(photos, "pictures", return_value=self.path):
            g = Gallery(self.app)
        self.addCleanup(g.shutdown)
        g.resize(360, 640)
        g.show()
        self.addCleanup(g.close)
        self.wait(g)
        self.assertEqual(g.album.paths, [source])
        g.open(source)
        self.wait(g)
        canvas = g.canvas
        pt = QPoint(74, canvas.height() // 2)
        with patch.object(photos, "predict_mask", return_value=self.subjects()) as predict:
            QTest.mousePress(canvas, Qt.LeftButton, pos=pt)
            QTest.mouseMove(canvas, pt + QPoint(50, 0))
            QTest.mouseRelease(canvas, Qt.LeftButton, pos=pt + QPoint(50, 0))
            self.assertFalse(canvas.press.isActive())
            predict.assert_not_called()
            for cycle in range(3):
                QTest.mousePress(canvas, Qt.LeftButton, pos=pt)
                QTest.qWait(550)
                QTest.mouseRelease(canvas, Qt.LeftButton, pos=pt)
                self.wait(g)
                self.assertIsNotNone(canvas.subject, g.hint.text())
                if cycle == 0:
                    g.back()
                    self.assertIsNone(canvas.subject)
                    self.assertFalse(g.stickers.exists())
                    continue
                QTest.mousePress(canvas, Qt.LeftButton, pos=pt)
                QTest.mouseMove(canvas, pt + QPoint(35, 20))
                QTest.mouseRelease(canvas, Qt.LeftButton, pos=pt + QPoint(35, 20))
                self.assertEqual(canvas.offset.x(), 35)
                g.save.click()
                self.wait(g)
                self.assertIsNone(canvas.subject)
        g.back()
        g.sticker_tab.click()
        self.wait(g)
        self.assertEqual(len(g.album.paths), 2)
        self.assertEqual(source.read_bytes(), original)
        for path in g.album.paths:
            self.assertEqual(path.parent, self.path / "stickers")
            image = photos.load(path)
            self.assertLess(image.width(), 40)
            self.assertTrue(image.hasAlphaChannel())

    def test_cutout(self):
        sample = (
            Path(__file__).resolve().parents[3] / "docs/devices/oneplus-fajita-fajita/photo.jpg"
        )
        if not sample.is_file() or not Path("dist/zorro-host").exists():
            self.skipTest("Requires the host build and sample photo")
        self.ui.read(sample)
        self.wait()
        page = self.ui.nav.currentWidget()
        page.cut.click()
        self.wait()
        result = page.preview.image
        self.assertTrue(page.dirty, self.ui.notice.text())
        self.assertEqual(result.size(), page.preview.original.size())
        self.assertLess(result.pixelColor(0, 0).alpha(), 10)
        self.assertGreater(
            result.pixelColor(result.width() // 2, result.height() // 2).alpha(), 240
        )

    def test_stop(self):
        w = self.ui
        w.model.path().parent.mkdir()
        self.install(w.model)

        def reply(model, messages, stop, status):
            stop.wait(2)
            return iter(())

        w.prefill("Help")
        with patch.object(w.engine, "reply", reply):
            w.ask()
            w.send_or_stop()
            self.wait()
        self.assertEqual(w.input.toPlainText(), "Help")
        self.assertFalse(w.chat)
        self.assertTrue(w.input.isEnabled())


if __name__ == "__main__":
    unittest.main()
