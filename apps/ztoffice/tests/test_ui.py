"""A phone-sized Qt integration pass against the real worker."""

import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

os.environ["QT_QPA_PLATFORM"] = "offscreen"
os.environ["ZTOFFICE_LANG"] = "en"
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from PySide6.QtCore import QPoint, Qt
from PySide6.QtTest import QTest

from main import STYLE, Office, ztos
from ui.editor import InlineParagraph, TextBlock
from ui.hub import FileRow, Pin


class Phone(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = ztos.App([])
        cls.app.qt.setStyleSheet(STYLE)

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        os.environ["XDG_STATE_HOME"] = temp.name
        self.ui = Office(self.app)
        self.addCleanup(self.ui.shutdown)
        self.ui.resize(360, 640)
        self.ui.show()
        self.addCleanup(self.ui.close)
        QTest.qWait(100)

    def click(self, w):
        self.assertTrue(w.isVisible() and w.isEnabled())
        QTest.mouseClick(w, Qt.LeftButton)
        QTest.qWait(160)
        self.wait()

    def wait(self):
        for _ in range(150):
            if self.ui.engine and self.ui.engine.pending:
                QTest.qWait(15)
            else:
                break
        QTest.qWait(25)
        self.assertFalse(self.ui.banner.isVisible(), self.ui.message.text())
        self.assertTrue(self.ui.stack.isEnabled())

    def test_hub_grid_row_undo_save(self):
        u = self.ui
        self.click(u.hub.page.currentWidget().findChildren(FileRow)[1])
        e = u.editor
        table = e.body.table
        pos = table.visualRect(e.body.grid.index(1, 1)).center()
        QTest.mouseClick(table.viewport(), Qt.LeftButton, pos=pos)
        QTest.qWait(180)
        self.assertEqual(e.body.where.text(), "B2")
        self.click(e.body.value)
        e.field.setText("1500")
        QTest.keyClick(e.field, Qt.Key_Return)
        self.wait()
        self.assertEqual(e.body.grid.cell(5, 1)[0], "2105")
        self.assertTrue(u.draft.is_file())
        self.click(e.undo)
        self.assertEqual(e.body.grid.cell(5, 1)[0], "2055")
        self.click(e.redo)
        self.click(e.body.where)
        self.assertTrue(e.body.form.isVisible())
        self.click(e.save)
        u.picker.show_folder(self.dir)
        u.picker.name.setText("first")
        QTest.keyClick(u.picker.name, Qt.Key_Return)
        self.wait()
        self.assertEqual(u.path, self.dir / "first.xlsx")
        self.assertTrue(u.path.exists())
        self.click(e.home)
        self.click(e.home)
        self.click(u.hub.page.currentWidget().findChild(Pin))
        self.click(u.hub.buttons[1])
        self.click(u.hub.page.currentWidget().findChild(FileRow))
        self.assertEqual(u.editor.body.grid.cell(5, 1)[0], "2105")

    def test_new_edit_and_recover(self):
        u = self.ui
        self.click(u.hub.new)
        self.click(u.picker.findChildren(FileRow)[0])
        self.click(u.editor.body.findChild(TextBlock))
        u.editor.body.findChild(InlineParagraph).setPlainText("Brouillon")
        u.editor.confirm()
        self.wait()
        self.assertTrue(u.draft.is_file())
        u.exit_file()
        QTest.qWait(80)
        self.click(u.hub.page.currentWidget().findChildren(FileRow)[0])
        self.assertEqual(u.editor.data["blocks"][0][0], "Brouillon")

    def test_inline_split_and_undo(self):
        u = self.ui
        self.click(u.hub.page.currentWidget().findChildren(FileRow)[0])
        e = u.editor
        self.assertIsNone(e.field)
        blocks = e.body.view.findChildren(TextBlock)
        pos = QPoint(80, 21)
        QTest.mouseClick(blocks[2], Qt.LeftButton, pos=pos)
        QTest.qWait(180)
        field = e.body.inline[2][0]
        self.assertTrue(field.hasFocus())
        caret = field.textCursor().position()
        before = field.toPlainText()
        self.assertTrue(0 < caret < len(before))
        QTest.keyClick(field, Qt.Key_Return)
        QTest.keyClicks(field, "Extra ")
        QTest.qWait(60)
        self.click(blocks[0])
        e.body.inline[0][0].setPlainText("Voyage à Gaspé")
        self.click(e.done)
        self.assertEqual(e.data["blocks"][0][0], "Voyage à Gaspé")
        self.assertEqual(e.data["blocks"][2][0], before[:caret])
        self.assertEqual(e.data["blocks"][3][0], "Extra " + before[caret:])
        self.click(e.undo)
        self.assertEqual(e.data["blocks"][2][0], before)
        self.click(e.redo)
        self.assertEqual(e.data["blocks"][3][0], "Extra " + before[caret:])

    def test_hub_tracks_drag_wrap_and_cancel(self):
        hub = self.ui.hub
        page = hub.page
        self.assertEqual(hub.footer.width(), hub.width())
        start = hub.footer.grab().toImage()
        file = page.currentWidget().findChild(FileRow)
        QTest.mousePress(file, Qt.LeftButton, pos=QPoint(250, 25))
        QTest.mouseMove(file, QPoint(102, 25), delay=40)
        self.assertEqual(file.parentWidget().mapTo(hub, QPoint(0, 0)).x(), 20 - 148)
        self.assertAlmostEqual(hub.footer.travel, 148 / page.width())
        self.assertNotEqual(hub.footer.grab().toImage(), start)
        # Release at the same screen coordinate after the row moved.
        QTest.mouseRelease(file, Qt.LeftButton, pos=QPoint(250, 25))
        QTest.qWait(320)
        self.assertIsNone(self.ui.editor)
        self.assertEqual(page.position, 1)
        self.assertEqual(page.currentWidget().x(), 0)
        for n in (2, 0):
            self.click(hub.buttons[n])
            QTest.qWait(100)
        self.assertEqual(hub.footer.grab().toImage(), start)
        QTest.mousePress(hub, Qt.LeftButton, pos=QPoint(160, 100))
        QTest.mouseMove(hub, QPoint(181, 100))
        QTest.mouseRelease(hub, Qt.LeftButton, pos=QPoint(181, 100))
        QTest.qWait(300)
        self.assertEqual(page.position, 0)
        self.assertEqual(page.currentWidget().x(), 0)

    def test_sample_slides(self):
        u = self.ui
        self.click(u.hub.page.currentWidget().findChildren(FileRow)[2])
        self.click(u.editor.body.findChildren(TextBlock)[0])
        u.editor.field.setText("Hello")
        u.editor.confirm()
        self.wait()
        self.assertEqual(u.editor.data["slides"][0][0][1], "Hello")

    def test_gpu_swipe_wrap_interrupt_and_land(self):
        hub = self.ui.hub
        page = hub.page
        layer = Mock()
        textures = {}
        layer.upload.side_effect = textures.__setitem__
        layer.has.side_effect = textures.__contains__
        with patch.object(ztos, "_layer_of", return_value=layer):
            for _ in range(9):
                page._prepare()
            self.assertEqual(len(textures), 9)
            layer.upload.reset_mock()
            QTest.mousePress(hub, Qt.LeftButton, pos=QPoint(50, 120))
            QTest.mouseMove(hub, QPoint(214, 120))
            layer.begin.assert_called_once()
            frame = layer.begin.call_args.args[2]
            self.assertEqual(page.currentWidget().x(), 0)
            self.assertEqual(hub.footer.travel, 0)
            self.assertEqual(page.travel, -0.5)
            quads = frame()
            self.assertEqual([q.key for q in quads[1:3]], [("office-page", 2), ("office-page", 0)])
            self.assertEqual(quads[1].src.width(), 0.5)
            self.assertEqual(quads[1].corners[1], quads[2].corners[0])
            for i in range(5):
                tiles = [q for q in quads if q.key == ("office-fold", i)]
                self.assertAlmostEqual(tiles[0].src.left(), 2.5 / 3)
                self.assertAlmostEqual(tiles[-1].corners[1][0], hub.footer.width())
                for a, b in zip(tiles, tiles[1:]):
                    self.assertAlmostEqual(a.corners[1][0], b.corners[0][0])
            QTest.mouseRelease(hub, Qt.LeftButton, pos=QPoint(214, 120))
            page.motion.setCurrentTime(45)
            QTest.mousePress(hub, Qt.LeftButton, pos=QPoint(220, 120))
            QTest.mouseMove(hub, QPoint(80, 120))
            QTest.mouseRelease(hub, Qt.LeftButton, pos=QPoint(80, 120))
            QTest.qWait(330)
            layer.upload.assert_not_called()
            layer.end.assert_called_once_with(page)
            self.assertIsNone(page._layer)
            self.assertEqual(page.currentWidget().x(), 0)
            self.assertEqual(page.position, 0)
            self.assertEqual(hub.footer.travel, 0)

    def test_gpu_upload_failure_keeps_swipes_working(self):
        page = self.ui.hub.page
        layer = Mock()
        layer.upload.side_effect = RuntimeError("texture allocation failed")
        with patch.object(ztos, "_layer_of", return_value=layer):
            page.select(2)
            QTest.qWait(320)
            layer.begin.assert_not_called()
            self.assertEqual(page.position, 2)
            self.assertEqual(page.currentWidget().x(), 0)
            self.assertEqual(self.ui.hub.footer.travel, 2)

    def test_gpu_refresh_scroll_and_hide(self):
        hub = self.ui.hub
        page = hub.page
        self.ui.history["recent"] = [f"/tmp/sample{i}.docx" for i in range(10)]
        hub.refresh()
        scroll = page.currentWidget().verticalScrollBar()
        for _ in range(100):
            if scroll.maximum() >= 80:
                break
            QTest.qWait(15)
        self.assertGreaterEqual(scroll.maximum(), 80)
        layer = Mock()
        with patch.object(ztos, "_layer_of", return_value=layer):
            page._upload(layer)
            layer.upload.reset_mock()
            scroll.setValue(80)
            self.assertEqual(scroll.value(), 80)
            page.select(1)
            layer.upload.assert_called_once()
            self.assertEqual(layer.upload.call_args.args[0], ("office-page", 0))
            hub.hide()
            layer.end.assert_called_once_with(page)
            self.assertIsNone(page._layer)
            self.assertEqual(page.currentWidget().x(), 0)
            hub.show()
            hub.refresh()
            layer.upload.reset_mock()
            page.select(0)
            self.assertTrue(any(c.args[0] == ("office-page", 0) for c in layer.upload.call_args_list))
            page.select(0, False)
            self.assertIsNone(page._layer)


if __name__ == "__main__":
    unittest.main()
