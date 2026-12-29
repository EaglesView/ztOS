import os, sys, tempfile, time, unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT.parents[1] / "sdk/runtime")]; sys.dont_write_bytecode = True
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QColor, QImage, QPainter
import brain, library, pixels
pixels.use(os.environ.get("PIXELS", str(ROOT / "runtime/libpixels.so")))

def picture(w=200, h=120, colour="#336699", alpha=False):
    i = QImage(w, h, QImage.Format_ARGB32 if alpha else QImage.Format_RGB32); i.fill(QColor(colour)); return i

class Case(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory(); self.home = Path(self.t.name); self.addCleanup(self.t.cleanup)
        self.lib = library.Library(self.home)
    def put(self, name, image=None):
        p = self.home / name; p.parent.mkdir(parents=True, exist_ok=True); self.assertTrue((image or picture()).save(str(p))); return str(p)
    def look(self): self.lib.take(self.lib.look())

class LibraryTests(Case):
    def test_camera_roll_is_only_the_cameras(self):
        a = self.put("Pictures/ztCamera/IMG_261228_145030_0.png"); self.put("Pictures/memes/x.jpg")
        s = self.put("Pictures/stickers/s.png"); self.put("Pictures/loose.png"); self.put("Pictures/.hidden/no.png")
        self.look()
        self.assertEqual([p.path for p in self.lib.roll()], [a])
        self.assertEqual(list(self.lib.folders()), ["memes", "Pictures"])
        self.assertEqual([p.path for p in self.lib.sticker_photos()], [s])
        self.assertEqual(len(self.lib.photos), 4)
    def test_when_it_was_taken(self):
        self.assertEqual(time.localtime(library.taken("IMG_261228_145030_0.png", 5e8))[:6], (2026, 12, 28, 14, 50, 30))
        self.assertEqual(time.localtime(library.taken("20240102_030405.jpg", 0))[:3], (2024, 1, 2))
        self.assertEqual(library.taken("IMG_700101_020504_0.png", 7000), 0.0)
        self.assertEqual(library.taken("cat.jpg", 1.7e9), 1.7e9)
        self.assertEqual(library.taken("IMG_269999_999999.png", 1.7e9), 1.7e9)
    def test_albums_move_nothing(self):
        a = self.put("Pictures/ztCamera/IMG_261228_145030_0.png"); self.look()
        self.assertEqual(self.lib.new_album("  My  trip "), ""); self.assertEqual(self.lib.new_album("my TRIP"), "taken")
        self.assertEqual(self.lib.new_album("  "), "empty")
        self.lib.put("My trip", [a, a]); self.assertEqual(len(self.lib.album("My trip")), 1)
        self.assertEqual(self.lib.rename_album("My trip", "Trip"), ""); self.assertEqual(len(self.lib.album("Trip")), 1)
        self.assertTrue(os.path.exists(a)); self.lib.take_out("Trip", [a]); self.assertEqual(self.lib.album("Trip"), [])
        self.lib.drop_album("Trip"); self.assertTrue(os.path.exists(a)); self.assertEqual(len(self.lib.roll()), 1)
    def test_favourites(self):
        a = self.put("Pictures/a.png"); self.look(); self.lib.favour([a], True); self.lib.favour([a], True)
        self.assertTrue(self.lib.is_favourite(a)); self.assertEqual(len(self.lib.favourites()), 1)
        self.lib.favour([a], False); self.assertFalse(self.lib.favourites())
    def test_delete_and_bring_back(self):
        a, b = self.put("Pictures/é 1/a.png"), self.put("Pictures/b/a.png"); self.look()
        self.assertEqual(self.lib.delete([a, b]), []); self.assertFalse(os.path.exists(a)); self.assertFalse(self.lib.photos)
        gone = dict((was, p.path) for p, was in self.lib.deleted()); self.assertEqual(set(gone), {a, b})
        self.assertTrue(self.lib.restore(gone[a], a)); self.assertTrue(os.path.exists(a))
        self.put("Pictures/b/a.png"); self.assertFalse(self.lib.restore(gone[b], b))
        with self.assertRaises(ValueError): self.lib.destroy(a)
        self.lib.destroy(gone[b]); self.assertFalse(self.lib.deleted()); self.assertTrue(os.path.exists(a))
    def test_only_its_own_deleted_things(self):
        a = self.put("Documents/a.png"); self.lib.delete([a]); self.assertEqual(self.lib.deleted(), [])
    def test_copies_never_write_over(self):
        a = self.put("Pictures/a.png"); before = Path(a).read_bytes()
        one = library.save_copy(picture(), a); two = library.save_copy(picture(), one); cut = library.save_copy(picture(alpha=True), a, self.lib.stickers, "sticker")
        self.assertEqual([Path(x).name for x in (one, two, cut)], ["a-edit.jpg", "a-edit-2.jpg", "a-sticker.png"]); self.assertEqual(Path(a).read_bytes(), before)
        self.assertFalse(list(self.home.rglob("*.new")))
    def test_thumbs(self):
        wide = self.put("Pictures/w.png", picture(900, 90)); s = self.put("Pictures/s.png", QImage(50, 100, QImage.Format_ARGB32)); self.look()
        t = library.Thumbs(self.home / "cache")
        for p in self.lib.photos:
            i = t.get(p); self.assertFalse(i.isNull()); self.assertEqual(max(i.width(), i.height()), 256)
            self.assertEqual(i.hasAlphaChannel(), p.path == s); self.assertEqual(t.get(p).size(), i.size())
        self.assertEqual(len(list((self.home / "cache").iterdir())), 2)
    def test_bad_file(self):
        p = self.home / "Pictures/bad.jpg"; p.parent.mkdir(); p.write_bytes(b"no"); self.look()
        self.assertTrue(library.Thumbs(self.home / "c").get(self.lib.photos[0]).isNull()); self.assertTrue(library.load(str(p)).isNull())

class FilmTests(Case):
    def film(self, name, seconds=2, size="64x36", kind="testsrc2"):
        import shutil, subprocess
        if not shutil.which("ffmpeg"): self.skipTest("no ffmpeg")
        p = self.home / name; p.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", f"{kind}=s={size}:r=10:d={seconds}", "-c:v", "mpeg4", str(p)], check=True)
        return str(p)
    def test_videos_are_in_the_roll(self):
        v = self.film("Pictures/ztCamera/VID_261229_040402.mp4"); a = self.put("Pictures/ztCamera/IMG_261228_145030_0.png"); self.look()
        self.assertEqual([p.path for p in self.lib.roll()], [v, a]); self.assertEqual([p.film for p in self.lib.roll()], [True, False])
        t = library.Thumbs(self.home / "cache"); film = self.lib.roll()[0]
        self.assertEqual(library.Films.long(film), 0.0); self.assertEqual(t.get(film).size().width(), 256)
        self.assertAlmostEqual(library.Films.long(film), 2, 1); self.assertEqual(library.load(v).size().toTuple(), (64, 36))
        self.assertEqual(self.lib.delete([v]), []); self.assertEqual([was for _, was in self.lib.deleted()], [v])
        t.tidy([]); self.assertTrue(library.Films.files(film)[0].exists())
    def test_a_video_that_is_not_one(self):
        p = self.home / "Pictures/bad.mp4"; p.parent.mkdir(); p.write_bytes(b"no"); library.Thumbs(self.home / "c")
        self.assertTrue(library.load(str(p)).isNull()); self.assertFalse(list((self.home / "c").iterdir()))


class AcrossTests(Case):
    def test_covers_find_their_places(self):
        from PySide6.QtWidgets import QApplication, QWidget
        app = QApplication.instance() or QApplication([])
        import grid
        c = grid.Covers([QWidget() for _ in range(5)])
        for width, columns in ((328, 2), (658, 4)):
            c.resize(width, 10); c._lay(width)
            boxes = [w.geometry() for w in c.covers]
            self.assertEqual(len({b.x() for b in boxes}), columns)
            self.assertTrue(all(b.right() < width and b.bottom() < c.height() for b in boxes))
            self.assertFalse(any(a.intersects(b) for i, a in enumerate(boxes) for b in boxes[:i]))

class PixelTests(Case):
    def test_adjust(self):
        i = picture(4, 4, "#406080")
        self.assertEqual(pixels.adjusted(i).pixelColor(0, 0), i.pixelColor(0, 0))
        self.assertGreater(pixels.adjusted(i, light=.5).pixelColor(0, 0).lightness(), i.pixelColor(0, 0).lightness())
        g = pixels.adjusted(i, colour=-1).pixelColor(0, 0); self.assertLessEqual(max(g.red(), g.green(), g.blue()) - min(g.red(), g.green(), g.blue()), 1)
        w = pixels.adjusted(i, warmth=1).pixelColor(0, 0); self.assertGreater(w.red(), 0x40); self.assertLess(w.blue(), 0x80)
        self.assertEqual(i.pixelColor(0, 0), QColor("#406080"))
    def test_suggestion(self):
        l, c = pixels.suggestion(picture(50, 50, "#202020")); self.assertGreater(l, 0)
        g = QImage(256, 8, QImage.Format_RGB32)
        for x in range(256):
            for y in range(8): g.setPixelColor(x, y, QColor(x, x, x))
        l, c = pixels.suggestion(g); self.assertLess(abs(l), .05); self.assertLess(c, .05)
    def scene(self):
        i = picture(800, 600, "#e0e0d0"); m = QImage(320, 320, QImage.Format_Grayscale8); m.fill(0)
        for q, k in ((i, 1), (m, 0)):
            p = QPainter(q); p.setRenderHint(QPainter.Antialiasing); p.setPen(Qt.NoPen)
            for col, r in (("#b02020", QRectF(100, 100, 250, 300)), ("#2020b0", QRectF(500, 200, 200, 200))):
                if not k: r = QRectF(r.x() * .4, r.y() * 320 / 600, r.width() * .4, r.height() * 320 / 600)
                p.setBrush(QColor(col) if k else QColor("white")); p.drawEllipse(r)
            p.end()
        return i, b"".join(bytes(m.constScanLine(y))[:320] for y in range(320))
    def test_only_what_was_tapped(self):
        i, m = self.scene(); cut, rect = pixels.cut_out(i, m, 225 / 800, 250 / 600)
        self.assertTrue(cut.hasAlphaChannel()); self.assertLess(rect.right(), 400); self.assertLess(abs(rect.x() - 100), 20)
        c = cut.pixelColor(cut.width() // 2, cut.height() // 2); self.assertEqual((c.alpha(), c.red()), (255, 0xb0)); self.assertEqual(cut.pixelColor(0, 0).alpha(), 0)
        # the background does not cling to its edge
        for y in range(0, cut.height(), 7):
            for x in range(cut.width()):
                p = cut.pixelColor(x, y)
                if p.alpha() > 40: self.assertLess(p.green(), 120, (x, y, p.alpha()))
    def test_near_and_nowhere(self):
        i, m = self.scene(); self.assertIsNotNone(pixels.cut_out(i, m, 90 / 800, 250 / 600)); self.assertIsNone(pixels.cut_out(i, m, .5, .95)); self.assertIsNone(pixels.cut_out(i, b"", .5, .5))
    def test_edges_of_the_mask(self):
        i, m = self.scene(); self.assertIsNotNone(pixels.cut_out(i, b"\xff" * 102400, .999, .999))
        self.assertIsNotNone(pixels.cut_out(picture(3, 900), b"\xff" * 102400, 0, 0))
    def test_rgb(self): self.assertEqual(pixels.rgb(picture(77, 31, "#102030"), 224), bytes([0x10, 0x20, 0x30]) * 224 * 224); self.assertEqual(pixels.rgb(QImage(9, 9, QImage.Format_ARGB32), 7)[:3] != None, True)

class SearchTests(Case):
    def test_index(self):
        import array, math
        f = self.home / "i"; x = brain.Index(f); self.put("Pictures/a.png"); self.put("Pictures/b.png"); self.put("Pictures/c.png"); self.look(); a, b, c = self.lib.photos
        v = lambda *n: array.array("f", n).tobytes()
        x.add(a.key, v(1, 0)); x.add(b.key, v(0, 1)); self.assertEqual(x.missing(self.lib.photos), [c]); x.save()
        y = brain.Index(f); self.assertEqual(y.find(self.lib.photos, v(1, 0)), ([a], [])); self.assertEqual(y.find(self.lib.photos, v(-1, 0)), ([], []))
        self.assertEqual(y.find(self.lib.photos, v(.02, 0)), ([], [a]))      # not sure, but the closest
        y.keep_only([b]); self.assertEqual(list(y.rows), [b.key]); f.write_bytes(b"ztgallery1junk"); self.assertEqual(brain.Index(f).rows, {})
    def test_dates(self):
        self.put("Pictures/ztCamera/IMG_261228_145030_0.png"); self.put("Pictures/ztCamera/IMG_251201_145030_0.png"); self.look(); P = self.lib.photos
        now = time.mktime((2026, 12, 29, 1, 0, 0, 0, 0, -1))
        self.assertEqual(len(brain.by_date("December", P)), 2); self.assertEqual(len(brain.by_date("décembre 2025", P)), 1); self.assertEqual(len(brain.by_date("hier", P, now)), 1)
        self.assertIsNone(brain.by_date("a cat", P)); self.assertEqual(brain.by_date("today", P, now), [])
    def test_french(self):
        self.assertEqual(brain.in_english("un chat sur le lit"), "a cat on bed"); self.assertEqual(brain.in_english("a rose bus"), "a rose bus"); self.assertEqual(brain.in_english("red car"), "red car")
    def test_words(self):
        d = os.environ.get("CLIP")
        if not d: self.skipTest("CLIP not given")
        w = brain.Words(Path(d) / "vocab.json", Path(d) / "merges.txt")
        self.assertEqual(w.encode("a photo of a cat"), [49406, 320, 1125, 539, 320, 2368, 49407])

if __name__ == "__main__": unittest.main()
