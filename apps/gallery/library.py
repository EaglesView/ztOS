"""The photos on the phone: where they are, which are the camera's own, the
albums made of them, and the small pictures of them. Nothing here has a screen.

A folder is a folder: the camera's is the camera roll, stickers go in theirs,
any other shows under "folders". An album is a list the user made: putting a
photo in one moves and copies nothing, and taking it out loses nothing."""

import hashlib
import os
import re
import subprocess
import time
import urllib.parse
from pathlib import Path

from PySide6.QtCore import QRect, QSize, Qt
from PySide6.QtGui import QImage, QImageIOHandler, QImageReader

KINDS = {"jpg", "jpeg", "jfif", "png", "webp", "bmp", "gif", "heic", "heif", "avif", "tif", "tiff"}
FILMS = {"mp4", "m4v", "mov", "webm", "mkv", "3gp", "avi"}
ROLL = ("ztCamera", "Camera", "DCIM")   # the camera's folders, in ~/Pictures (and ~/DCIM)
MOST = 24_000_000                       # pixels: more than any phone here takes
THUMB = 256


def readable() -> set:
    return FILMS | KINDS & {bytes(f).decode() for f in QImageReader.supportedImageFormats()}


def is_film(path: str) -> bool:
    return path.rsplit(".", 1)[-1].lower() in FILMS


class Photo:
    __slots__ = ("path", "when", "stamp", "size")

    def __init__(self, path: str, stat: os.stat_result):
        self.path, self.stamp, self.size = path, stat.st_mtime_ns, stat.st_size
        self.when = taken(os.path.basename(path), stat.st_mtime)

    @property
    def film(self) -> bool:
        return is_film(self.path)

    @property
    def key(self) -> str:
        """Changes when the picture does."""
        return hashlib.sha1(f"{self.path}\0{self.stamp}\0{self.size}".encode()).hexdigest()[:24]


def taken(name: str, modified: float) -> float:
    """When it was taken: the camera writes it in the name, and a copied file
    keeps its name but not its time. 0 when nobody knows: a phone that has
    lost its clock says 1970."""
    m = re.search(r"(?<!\d)((?:20)?\d{6})[_-]?(\d{6})(?!\d)", name)
    if m:
        try:
            made = time.mktime(time.strptime(m[1][-6:] + m[2], "%y%m%d%H%M%S"))
            if 946684800 < made < time.time() + 2 * 86400:
                return made
        except (ValueError, OverflowError):
            pass
    return modified if modified > 946684800 else 0.0


class Library:
    def __init__(self, home=None, saved=None, save=None):
        self.home = Path(home or Path.home())
        self.pictures = self.home / "Pictures"
        self.trash = self.home / ".local/share/Trash"
        self.stickers = self.pictures / "stickers"
        self.saved = saved if saved is not None else {}
        self._save = save or (lambda: None)
        self.saved.setdefault("albums", {})
        self.saved.setdefault("favourites", [])
        self.photos: list = []
        self.by_path: dict = {}
        self.guests: dict = {}          # opened from elsewhere: shown, not kept

    # what there is
    def roots(self) -> list:
        return [p for p in (self.pictures, self.home / "DCIM") if p.is_dir()]

    def look(self, stop=lambda: False) -> list:
        """Every photo, newest first. Slow: not on the screen's thread."""
        kinds, found = readable(), []
        for root in self.roots():
            for folder, dirs, files in os.walk(root):
                dirs[:] = [d for d in dirs if not d.startswith(".")]
                if stop():
                    return []
                for name in files:
                    if name.startswith(".") or name.rsplit(".", 1)[-1].lower() not in kinds:
                        continue
                    path = os.path.join(folder, name)
                    try:
                        if os.path.isfile(path):
                            found.append(Photo(path, os.stat(path)))
                    except OSError:
                        pass
        found.sort(key=lambda p: (p.when, p.stamp), reverse=True)
        return found

    def take(self, photos: list):
        self.photos = photos
        self.by_path = {**self.guests, **{p.path: p for p in photos}}

    def is_roll(self, path: str) -> bool:
        path = Path(path)
        if self.home / "DCIM" in path.parents:
            return True
        return any(self.pictures / name in path.parents for name in ROLL)

    def roll(self) -> list:
        return [p for p in self.photos if self.is_roll(p.path)]

    def favourites(self) -> list:
        return self._listed(self.saved["favourites"])

    def sticker_photos(self) -> list:
        return [p for p in self.photos if self.stickers in Path(p.path).parents]

    def folders(self) -> dict:
        """The other folders with pictures in them: name -> photos."""
        out: dict = {}
        for p in self.photos:
            folder = Path(p.path).parent
            if self.is_roll(p.path) or folder == self.stickers or self.stickers in folder.parents:
                continue
            name = "Pictures" if folder == self.pictures else str(folder.relative_to(self.pictures))
            out.setdefault(name, []).append(p)
        return dict(sorted(out.items(), key=lambda kv: kv[0].lower()))

    # the user's albums
    def _short(self, path: str) -> str:
        return os.path.relpath(path, self.home)

    def _listed(self, names: list) -> list:
        want = {str(self.home / n) for n in names}
        return [p for p in self.photos if p.path in want]

    def albums(self) -> dict:
        return {name: self._listed(names) for name, names in self.saved["albums"].items()}

    def album(self, name: str) -> list:
        return self._listed(self.saved["albums"].get(name, []))

    def new_album(self, name: str) -> str:
        """Returns what is wrong with the name, or nothing."""
        name = " ".join(name.split())
        if not name:
            return "empty"
        if any(name.lower() == n.lower() for n in self.saved["albums"]):
            return "taken"
        self.saved["albums"][name] = []
        self._save()
        return ""

    def rename_album(self, old: str, new: str) -> str:
        new = " ".join(new.split())
        if not new:
            return "empty"
        if any(new.lower() == n.lower() for n in self.saved["albums"] if n != old):
            return "taken"
        self.saved["albums"] = {new if n == old else n: v for n, v in self.saved["albums"].items()}
        self._save()
        return ""

    def drop_album(self, name: str):
        self.saved["albums"].pop(name, None)
        self._save()

    def put(self, name: str, paths: list):
        names = self.saved["albums"].setdefault(name, [])
        names.extend(n for n in map(self._short, paths) if n not in names)
        self._save()

    def take_out(self, name: str, paths: list):
        gone = set(map(self._short, paths))
        self.saved["albums"][name] = [n for n in self.saved["albums"].get(name, []) if n not in gone]
        self._save()

    def is_favourite(self, path: str) -> bool:
        return self._short(path) in self.saved["favourites"]

    def favour(self, paths: list, on: bool):
        names = [self._short(p) for p in paths]
        kept = [n for n in self.saved["favourites"] if n not in names]
        self.saved["favourites"] = kept + names if on else kept
        self._save()

    # deleting: to the wastebasket every Linux program knows (freedesktop.org's)
    def delete(self, paths: list) -> list:
        """Returns the ones it could not."""
        files, info = self.trash / "files", self.trash / "info"
        files.mkdir(parents=True, exist_ok=True)
        info.mkdir(parents=True, exist_ok=True)
        failed = []
        for path in paths:
            stem, dot, ext = os.path.basename(path).rpartition(".")
            n, note = 1, None
            while note is None:
                name = f"{stem}{'' if n == 1 else f'.{n}'}{dot}{ext}"
                try:
                    if (files / name).exists():
                        raise FileExistsError
                    note = open(info / (name + ".trashinfo"), "x")
                except FileExistsError:
                    n += 1
            with note:
                note.write("[Trash Info]\nPath=" + urllib.parse.quote(path) +
                           time.strftime("\nDeletionDate=%Y-%m-%dT%H:%M:%S\n"))
            try:
                os.rename(path, files / name)
                old = self.by_path.pop(path, None)
                if old:
                    self.photos.remove(old)
            except OSError:
                (info / (name + ".trashinfo")).unlink(missing_ok=True)
                failed.append(path)
        return failed

    def deleted(self) -> list:
        """[(photo in the wastebasket, where it was)], the last deleted first.
        Only pictures that were in the gallery: the rest is not its business."""
        out, kinds = [], readable()
        try:
            notes = list((self.trash / "info").glob("*.trashinfo"))
        except OSError:
            return []
        for note in notes:
            path = self.trash / "files" / note.name[:-len(".trashinfo")]
            try:
                m = re.search(r"^Path=(.+)$", note.read_text(), re.M)
                was = Path(urllib.parse.unquote(m[1])) if m else None
                if was is None or not any(r in was.parents for r in (self.pictures, self.home / "DCIM")):
                    continue
                if path.suffix[1:].lower() not in kinds or not path.is_file():
                    continue
                out.append((note.stat().st_mtime_ns, Photo(str(path), path.stat()), str(was)))
            except (OSError, UnicodeError):
                continue
        out.sort(key=lambda x: x[0], reverse=True)
        return [(p, was) for _, p, was in out]

    def restore(self, path: str, was: str) -> bool:
        if os.path.exists(was):
            return False
        try:
            os.makedirs(os.path.dirname(was), exist_ok=True)
            os.rename(path, was)
        except OSError:
            return False
        (self.trash / "info" / (os.path.basename(path) + ".trashinfo")).unlink(missing_ok=True)
        return True

    def destroy(self, path: str):
        """For good. Only ever something already in the wastebasket."""
        path = Path(path)
        if path.parent != self.trash / "files":
            raise ValueError("not in the wastebasket")
        path.unlink(missing_ok=True)
        (self.trash / "info" / (path.name + ".trashinfo")).unlink(missing_ok=True)


# ---- pictures from files, and to them ------------------------------------------

# Qt for Python makes its enums as they are first met. Two threads meeting one
# together crashed the app (on the phone, one start in three): so all of those the
# decoding threads use are met here, by the one thread that loads this.
_MET = (*(QImageIOHandler.Transformation(n) for n in range(8)), QImageReader().transformation(), QImageReader().error(),
        QImage(1, 1, QImage.Format_RGB32).format(), QImage.Format_ARGB32, QImage.Format_ARGB32_Premultiplied,
        QImage.Format_RGB888, QImage.Format_Alpha8, QImage.Format_Grayscale8, Qt.KeepAspectRatio, Qt.IgnoreAspectRatio,
        Qt.KeepAspectRatioByExpanding, Qt.SmoothTransformation, Qt.white, Qt.transparent)

def on_its_side(reader: QImageReader) -> bool:
    return bool(reader.transformation().value & 4)


def load(path: str, box: QSize = None) -> QImage:
    """The picture the right way up; with `box`, no larger than it needs to be
    to fill the screen (much faster for a JPEG). Of a video, its first picture."""
    if is_film(path):
        path = Films.of(path)[0]
    reader = QImageReader(path)
    reader.setAutoTransform(True)
    reader.setDecideFormatFromContent(True)
    size = reader.size()
    if size.isValid():
        want = QSize(size)
        if want.width() * want.height() > MOST:
            k = (MOST / (want.width() * want.height())) ** 0.5
            want = QSize(max(1, int(want.width() * k)), max(1, int(want.height() * k)))
        if box is not None:
            turned = on_its_side(reader)
            fit = size.scaled(box.transposed() if turned else box, Qt.KeepAspectRatio)
            if fit.width() < want.width():
                want = fit.expandedTo(QSize(1, 1))
        if want != size:
            reader.setScaledSize(want)
    image = reader.read()
    if image.isNull():
        return image
    return image.convertToFormat(QImage.Format_ARGB32 if image.hasAlphaChannel() else QImage.Format_RGB32)


def square(image: QImage, side: int = THUMB) -> QImage:
    """The middle of it, as the grid shows it. One with nothing behind it (a
    sticker) is shown whole."""
    if image.isNull():
        return image
    if image.hasAlphaChannel():
        small = image.scaled(side, side, Qt.KeepAspectRatio, Qt.SmoothTransformation)
        return small.convertToFormat(QImage.Format_ARGB32_Premultiplied)
    s = min(image.width(), image.height())
    # a face is nearer the top of a tall picture than its middle
    top = (image.height() - s) // (3 if image.height() > image.width() else 2)
    cut = image.copy(QRect((image.width() - s) // 2, top, s, s))
    return cut.scaled(side, side, Qt.IgnoreAspectRatio, Qt.SmoothTransformation)


class Films:
    """The first picture of each video, how long it is and how large, taken out once by
    ffmpeg and kept beside the small pictures. In software, always: the OnePlus 6's
    video chip has hung the whole phone."""
    folder = None

    @classmethod
    def files(cls, photo: Photo) -> tuple:
        return cls.folder / f"{photo.key}.film.jpg", cls.folder / f"{photo.key}.film.txt"

    @classmethod
    def of(cls, path: str) -> tuple:
        """(its picture's file, seconds). Slow the first time."""
        photo = Photo(path, os.stat(path))
        picture, words = cls.files(photo)
        if not words.exists() or not picture.exists():
            new = picture.with_name(f"{photo.key}.{os.getpid()}-{time.monotonic_ns():x}.jpg")
            try:
                subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y", "-hwaccel", "none", "-i", path, "-map", "0:v:0", "-frames:v", "1", "-q:v", "3", str(new)],
                               check=True, timeout=30, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                said = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", path],
                                      check=True, timeout=15, capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout
                os.replace(new, picture)
            except (OSError, subprocess.SubprocessError):
                new.unlink(missing_ok=True)
                return "", 0.0
            words.write_text(said)
        return str(picture), cls.long(photo)

    @classmethod
    def long(cls, photo: Photo) -> float:
        """Seconds; 0 as long as nobody has looked."""
        try:
            return float(cls.files(photo)[1].read_text())
        except (OSError, ValueError, TypeError):
            return 0.0


class Thumbs:
    """The small pictures, kept on the phone so that each is only made once."""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.folder.mkdir(parents=True, exist_ok=True)
        Films.folder = self.folder

    def file(self, photo: Photo, ext: str) -> Path:
        return self.folder / f"{photo.key}.{ext}"

    def get(self, photo: Photo) -> QImage:
        for ext in ("jpg", "png"):
            image = QImage(str(self.file(photo, ext)))
            if not image.isNull():
                return image
        # twice the size, then down: a square of a wide picture needs its height
        whole = load(photo.path, QSize(THUMB * 4, THUMB * 4))
        image = square(whole)
        if not image.isNull():
            ext = "png" if image.hasAlphaChannel() else "jpg"
            new = self.file(photo, f"{os.getpid()}-{id(image):x}.new")
            if image.save(str(new), "PNG" if ext == "png" else "JPG", -1 if ext == "png" else 88):
                os.replace(new, self.file(photo, ext))
            else:
                new.unlink(missing_ok=True)
        return image

    def tidy(self, photos: list):
        """Forget the ones whose pictures are gone."""
        keep = {p.key for p in photos}
        for f in self.folder.iterdir():
            if f.name.split(".")[0] not in keep and time.time() - f.stat().st_mtime > 86400:
                f.unlink(missing_ok=True)


def save_copy(image: QImage, source: str, folder=None, tag: str = "edit") -> str:
    """Beside the original (or in `folder`), under a name of its own: an
    original is never written over."""
    folder = Path(folder or os.path.dirname(source))
    folder.mkdir(parents=True, exist_ok=True)
    stem = re.sub(rf"-{tag}(-\d+)?$", "", Path(source).stem)
    ext, kind, quality = ("png", "PNG", -1) if image.hasAlphaChannel() else ("jpg", "JPG", 93)
    n = 1
    while True:
        path = folder / f"{stem}-{tag}{'' if n == 1 else f'-{n}'}.{ext}"
        try:
            os.close(os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644))
            break
        except FileExistsError:
            n += 1
    new = path.with_name(f".{path.name}.new")
    if not image.save(str(new), kind, quality):
        new.unlink(missing_ok=True)
        path.unlink(missing_ok=True)
        raise OSError("could not write the picture")
    os.replace(new, path)
    return str(path)
