"""native/pixels.c from Python: pictures in, pictures out."""

import ctypes as c
import math

from PySide6.QtCore import QRect, Qt
from PySide6.QtGui import QImage, QPainter

SIDE = 320
_MET = (QPainter.CompositionMode_DestinationIn, QPainter.CompositionMode_SourceOver)     # see library._MET
_lib = None


def use(path: str):
    global _lib
    lib = c.CDLL(path)
    f, i, p = c.c_float, c.c_int, c.c_void_p
    lib.adjust.argtypes = [p, i, i, i, f, f, f, f]
    lib.suggest.argtypes = [p, i, i, i, c.POINTER(f), c.POINTER(f)]
    lib.select_subject.argtypes = [p, i, i, i, p, p]
    lib.refine.argtypes = [p, i, p, i, i, i, i, f]
    lib.unfringe.argtypes = [p, i, p, i, i, i, i]
    lib.likeness.argtypes = [p, i, i, p, p]
    lib.opaque.argtypes = [p, i]
    for name in ("adjust", "suggest", "unfringe", "likeness", "opaque"):
        getattr(lib, name).restype = None
    _lib = lib


def opaque(at: int, count: int):
    """`count` pixels at that address of memory."""
    _lib.opaque(at, count)


def _at(image: QImage):
    """Where its pixels are. The view must outlive the call: keep it."""
    return (c.c_char * image.sizeInBytes()).from_buffer(image.bits())


def adjusted(image: QImage, light=0.0, contrast=0.0, colour=0.0, warmth=0.0) -> QImage:
    image = image.copy()
    if light or contrast or colour or warmth:
        _lib.adjust(_at(image), image.width(), image.height(), image.bytesPerLine(), light, contrast, colour, warmth)
    return image


def suggestion(image: QImage) -> tuple:
    light, contrast = c.c_float(), c.c_float()
    _lib.suggest(_at(image), image.width(), image.height(), image.bytesPerLine(), c.byref(light), c.byref(contrast))
    return light.value, contrast.value


def rgb(image: QImage, side: int) -> bytes:
    """As a model wants it: squeezed square, three bytes a pixel, on white if it
    has nothing behind it."""
    if image.hasAlphaChannel():
        flat = QImage(image.size(), QImage.Format_RGB32)
        flat.fill(Qt.white)
        p = QPainter(flat)
        p.drawImage(0, 0, image)
        p.end()
        image = flat
    # by halves first: straight down to so small skips most of the picture
    small = image.scaled(side, side, Qt.IgnoreAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_RGB888)
    data, line = bytes(small.constBits()), small.bytesPerLine()
    return data if line == side * 3 else b"".join(data[y * line:y * line + side * 3] for y in range(side))


def cut_out(image: QImage, mask: bytes, x: float, y: float):
    """The thing at (x, y) (0..1 of the picture), alone: (picture of it, where it
    was as a QRect); None when there is nothing there."""
    if not mask:
        return None
    keep, box = c.create_string_buffer(SIDE * SIDE), (c.c_int * 4)()
    if not _lib.select_subject(mask, SIDE, int(x * SIDE), int(y * SIDE), keep, box):
        return None
    sx, sy = image.width() / SIDE, image.height() / SIDE
    left, top = int(box[0] * sx), int(box[1] * sy)
    rect = QRect(left, top, min(image.width(), math.ceil((box[0] + box[2]) * sx)) - left,
                 min(image.height(), math.ceil((box[1] + box[3]) * sy)) - top)
    piece = image.copy(rect).convertToFormat(QImage.Format_ARGB32)
    most = 1600
    if max(rect.width(), rect.height()) > most:
        piece = piece.scaled(most, most, Qt.KeepAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_ARGB32)
    kept = keep.raw             # QImage only borrows it: it must live until copied
    small = QImage(kept, SIDE, SIDE, SIDE, QImage.Format_Grayscale8).copy(box[0], box[1], box[2], box[3])
    alpha = small.scaled(piece.size(), Qt.IgnoreAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_Grayscale8)
    w, h = piece.width(), piece.height()
    reach = max(2, round(3.0 * max(w / box[2], h / box[3])))
    px, al = _at(piece), _at(alpha)
    _lib.refine(px, piece.bytesPerLine(), al, alpha.bytesPerLine(), w, h, reach, 0.0006)
    _lib.unfringe(px, piece.bytesPerLine(), al, alpha.bytesPerLine(), w, h, min(8, reach))
    del px, al
    if piece.hasAlphaChannel() and image.hasAlphaChannel():
        # what had nothing behind it already keeps its own holes
        own = image.copy(rect).scaled(piece.size(), Qt.IgnoreAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_Alpha8)
        piece.setAlphaChannel(alpha)
        out = piece.convertToFormat(QImage.Format_ARGB32_Premultiplied)
        p = QPainter(out)
        p.setCompositionMode(QPainter.CompositionMode_DestinationIn)
        p.drawImage(0, 0, own)
        p.end()
        return out.convertToFormat(QImage.Format_ARGB32), rect
    piece.setAlphaChannel(alpha)
    return piece, rect


def likeness(rows: bytes, n: int, words: bytes) -> list:
    count = len(rows) // (4 * n)
    out = (c.c_float * count)()
    if count:
        _lib.likeness(rows, count, n, words, out)
    return list(out)
