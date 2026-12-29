"""What every page of the gallery shares: the library, the small pictures, the
models, and work done off the screen's thread."""

import os
import shutil
import struct
import sys
from collections import OrderedDict
from pathlib import Path

import ztos
from PySide6.QtCore import QFileSystemWatcher, QLocale, QObject, QSize, Qt, QThreadPool, QTimer, Signal

import brain
import library
import pixels

FRENCH = QLocale().language() == QLocale.French


def tr(en: str, fr: str) -> str:
    return fr if FRENCH else en


def count_of(n: int) -> str:
    return tr(f"{n} photo" if n == 1 else f"{n} photos", f"{n} photo" if n < 2 else f"{n} photos")


def counted(photos) -> str:
    """How many, and of what: photos, videos, or some of each."""
    n, films = len(photos), sum(library.is_film(getattr(p, "path", p)) for p in photos)
    if not films:
        return count_of(n)
    if films == n:
        return tr(f"{n} video" if n == 1 else f"{n} videos", f"{n} vidéo" if n < 2 else f"{n} vidéos")
    return tr(f"{n} items", f"{n} éléments")


def unpacked(home: Path) -> Path:
    """The compiled parts, as files: a program cannot be run from in the app's
    own archive."""
    here = Path(os.environ.get("ZTOS_APP_ROOT") or os.getcwd())
    if "!" not in str(here):
        return here / "runtime"
    archive = str(here).split("!", 1)[0]
    s = os.stat(archive)
    base = home / ".cache/ztos/gallery"
    to = base / f"runtime-{s.st_size:x}-{s.st_mtime_ns:x}"
    if not (to / "done").exists():
        for old in base.glob("runtime-*"):
            shutil.rmtree(old, ignore_errors=True)
        to.mkdir(parents=True, exist_ok=True)
        for name in ("brain", "libonnxruntime.so.1", "libpixels.so", "u2netp.onnx"):
            (to / name).write_bytes(ztos.resource(f"runtime/{name}"))
            (to / name).chmod(0o755)
        (to / "done").touch()
    return to


class Gallery(QObject):
    changed = Signal()              # photos, albums or favourites are not what they were
    thumbed = Signal(str)           # the small picture of this key is here
    looked = Signal()               # one more photo can be found by what is in it
    _do = Signal(object, object)

    def __init__(self, home=None):
        super().__init__()
        self.home = Path(home or Path.home())
        saved = ztos.store("albums")
        self.lib = library.Library(self.home, saved, saved.save)
        self.thumbs = library.Thumbs(self.home / ".cache/ztos/gallery/thumbs")
        self._do.connect(lambda f, a: f(a), Qt.QueuedConnection)
        self.pool = QThreadPool(self)
        self.pool.setMaxThreadCount(3)
        self.small: OrderedDict = OrderedDict()
        self.longs: dict = {}           # videos: seconds, by key
        self.asked: set = set()
        self.turn = 0
        self.scanning = self.scan_again = self.closed = False
        self.loaded = False
        runtime = unpacked(self.home)
        pixels.use(str(runtime / "libpixels.so"))
        models = Path(os.environ.get("GALLERY_MODELS") or self.home / ".local/share/ztos/data/ca.ztos.gallery/search")
        image, text = models / "image.onnx", models / "text.onnx"
        self.can_search = all((models / n).is_file() for n in ("image.onnx", "text.onnx", "vocab.json", "merges.txt"))
        self.models = models
        self._words, self._neutral, self.query = None, None, 0
        self.brain = brain.Brain([str(runtime / "brain"), str(runtime / "u2netp.onnx"),
                                  str(image) if self.can_search else "-", str(text) if self.can_search else "-"])
        self.index = brain.Index(self.home / ".local/share/ztos/data/ca.ztos.gallery/search.index")
        self.failed: set = set()
        self.masks: OrderedDict = OrderedDict()
        self.masking: dict = {}
        self.looking = False
        self.watch = QFileSystemWatcher(self)
        self._soon = QTimer(self, singleShot=True, interval=700)
        self._soon.timeout.connect(self.scan)
        self.watch.directoryChanged.connect(lambda _: self._soon.start())
        self._next = QTimer(self, singleShot=True, interval=250)
        self._next.timeout.connect(self._look_at_next)

    # work elsewhere, the answer here
    def away(self, work, done, how: int = 0):
        def run():
            try:
                value = work()
            except Exception as error:
                print("gallery:", error, file=sys.stderr, flush=True)
                value = error
            if not self.closed:
                self._do.emit(done, value)
        self.pool.start(run, how)

    def here(self, done):
        """`done`, but called on the screen's thread."""
        return lambda value: None if self.closed else self._do.emit(done, value)

    # what is there
    def scan(self):
        if self.scanning:
            self.scan_again = True
            return
        self.scanning = True

        def done(photos):
            self.scanning = False
            if isinstance(photos, Exception):
                photos = self.lib.photos
            first, self.loaded = not self.loaded, True
            if first or [(p.path, p.stamp) for p in photos] != [(p.path, p.stamp) for p in self.lib.photos]:
                self.lib.take(photos)
                self.changed.emit()
            folders = {str(r) for r in self.lib.roots()} | {os.path.dirname(p.path) for p in photos}
            new = folders - set(self.watch.directories())
            if new:
                self.watch.addPaths(sorted(new))
            if first and photos:
                keep = photos + [p for p, _ in self.lib.deleted()]
                self.away(lambda: self.thumbs.tidy(keep), lambda _: None, -5)
                self.index.keep_only(keep)
            self._next.start()
            if self.scan_again:
                self.scan_again = False
                self.scan()
        self.away(self.lib.look, done, 9)

    # small pictures
    def thumb(self, photo):
        image = self.small.get(photo.key)
        if image is not None:
            self.small.move_to_end(photo.key)
            return image
        if photo.key not in self.asked:
            self.asked.add(photo.key)
            self.turn += 1

            def done(image, key=photo.key):
                self.asked.discard(key)
                self.small[key] = library.QImage() if isinstance(image, Exception) else image
                if photo.film:
                    self.longs[key] = library.Films.long(photo)
                while len(self.small) > 360:
                    self.small.popitem(last=False)
                self.thumbed.emit(key)
            # what was asked for last is what is on the screen now
            self.away(lambda: self.thumbs.get(photo), done, min(5, 1 + self.turn // 1000))
        return None

    # the subject of a photo
    def warm(self):
        self.brain.ask("L", b"", lambda _: None, brain.Brain.SOON)

    def mask(self, photo, image, done, wanted=lambda: True):
        if photo.key in self.masks:
            done(self.masks[photo.key])
            return

        # the finger that rests on it and the hold that follows ask for the same one
        if photo.key in self.masking:
            self.masking[photo.key].append(done)
            return
        self.masking[photo.key] = [done]
        ztos.performance("big")

        def got(answer):
            if answer:
                self.masks[photo.key] = answer
                while len(self.masks) > 24:
                    self.masks.popitem(last=False)
            waiting = self.masking.pop(photo.key)
            if not self.masking:
                ztos.performance("normal")
            for each in waiting:
                each(answer)
        self.brain.ask("M", lambda: pixels.rgb(image, pixels.SIDE), self.here(got), brain.Brain.URGENT, wanted)

    # what is in each photo
    def _look_at_next(self):
        """One photo, then a pause: the phone stays cool and the lists smooth."""
        if self.looking or not self.can_search or self.closed:
            return
        power = ztos.battery()
        if not power.get("charging") and (power.get("percent") or 100) < 15:
            self._next.start(60_000)
            return
        photo = next((p for p in self.lib.photos if p.key not in self.index.rows and p.key not in self.failed), None)
        if photo is None:
            if self.index.unsaved:
                self.index.save()
            return
        self.looking = True

        def picture():
            image = library.load(photo.path, QSize(448, 448))
            return None if image.isNull() else pixels.rgb(image, brain.LOOK)

        def got(row):
            self.looking = False
            if row:
                self.index.add(photo.key, row)
            else:
                self.failed.add(photo.key)
            self.looked.emit()
            self._next.start()
        self.brain.ask("I", picture, self.here(got), brain.Brain.SPARE)

    def progress(self) -> tuple:
        known = sum(p.key in self.index.rows or p.key in self.failed for p in self.lib.photos)
        return known, len(self.lib.photos)

    def search(self, text: str, done):
        """`done(photos, sure)`: by date, by the name of the file, album or folder,
        and by what is in them, in that order. Not `sure`: only the closest."""
        photos = list(self.lib.photos)
        dated = brain.by_date(text, photos)
        if dated is not None:
            done(dated, True)
            return
        want = text.lower().strip()
        named = [p for p in photos if len(want) > 2 and want in os.path.basename(p.path).lower()]
        for groups in (self.lib.albums(), self.lib.folders()):
            for name, members in groups.items():
                if want == name.lower() or (len(want) > 2 and want in name.lower()):
                    named += members
        named = list(dict.fromkeys(named))
        if not self.can_search:
            done(named, True)
            return

        def numbers(said):
            if self._words is None:
                self._words = brain.Words(self.models / "vocab.json", self.models / "merges.txt")
            ids = self._words.encode(said)
            return struct.pack(f"<{len(ids)}q", *ids)

        self.query += 1
        query, rows = self.query, []
        said = brain.ways(text) + (() if self._neutral else brain.NEUTRAL)

        def got(row):
            rows.append(row)
            if len(rows) < len(said):
                return
            if all(rows):
                if len(rows) > 3:
                    self._neutral = rows[3:]
                inside, close = self.index.find(photos, brain.meaning(rows[:3], self._neutral))
            else:
                inside, close = [], []
            found = list(dict.fromkeys(named + inside))
            done(found or close, bool(found) or not close)
        for words in said:
            # words typed over since are not worth the trouble
            self.brain.ask("T", lambda w=words: numbers(w), self.here(got), brain.Brain.URGENT, lambda: query == self.query)

    def close(self):
        self.closed = True
        if self.index.unsaved:
            self.index.save()
        self.pool.clear()
        self.brain.close()
        self.pool.waitForDone(3000)
