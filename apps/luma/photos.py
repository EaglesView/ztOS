"""Local photo operations. The worker sees RGB pixels, never a path to a user's files."""

import ctypes.util
import hashlib
import re
import subprocess
from pathlib import Path

from PySide6.QtCore import (
    QBuffer,
    QFile,
    QFileDevice,
    QIODevice,
    QPoint,
    QRect,
    QSaveFile,
    QStandardPaths,
    Qt,
)
from PySide6.QtGui import QColor, QImage, QImageReader, QPainter, QTransform
from PySide6.QtWidgets import QSizePolicy, QWidget

import engine
from widgets import ACCENT, DIM, Icon, action, box, label, tr


def load(path):
    if not path.is_file() or path.stat().st_size > 24 * 1024**2:
        raise ValueError(
            tr("Choose a photo up to 24 MiB.", "Choisissez une photo de 24 Mio maximum.")
        )
    reader = QImageReader(str(path))
    reader.setAutoTransform(True)
    size = reader.size()
    if not size.isValid() or size.width() * size.height() > 16_000_000:
        raise ValueError(
            tr("Choose an image up to 16 MP.", "Choisissez une image de 16 Mpx maximum.")
        )
    image = reader.read()
    if image.isNull():
        raise ValueError(reader.errorString())
    return image


def on_white(image):
    result = QImage(image.size(), QImage.Format_RGB32)
    result.fill(Qt.white)
    p = QPainter(result)
    p.drawImage(0, 0, image)
    p.end()
    return result


def predict_mask(image, stop):
    runtime = engine.executable().parent
    small = image.scaled(320, 320, Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
    rgb = on_white(small).convertToFormat(QImage.Format_RGB888)
    with subprocess.Popen(
        [runtime / "cutout", runtime / "u2netp.onnx"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    ) as proc:
        data = bytes(rgb.constBits())
        for _ in range(240):
            if stop.is_set():
                proc.kill()
                return None
            try:
                mask, _ = proc.communicate(data, timeout=0.25)
                break
            except subprocess.TimeoutExpired:
                data = None
        else:
            proc.kill()
            raise TimeoutError(tr("Cutout timed out.", "Délai de détourage dépassé."))
    if proc.returncode == 3:
        raise ValueError(tr("No clear subject found.", "Aucun sujet distinct détecté."))
    if proc.returncode or len(mask) != 320 * 320:
        raise RuntimeError(tr("Cutout failed.", "Échec du détourage."))
    return mask


def remove_background(image, stop):
    mask = predict_mask(image, stop)
    if mask is None:
        return None
    alpha = QImage(mask, 320, 320, 320, QImage.Format_Grayscale8)
    result = image.convertToFormat(QImage.Format_ARGB32_Premultiplied)
    result.setAlphaChannel(
        alpha.scaled(image.size(), Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
    )
    return result


def mono(image):
    gray = image.convertToFormat(QImage.Format_Grayscale8)
    if image.hasAlphaChannel():
        gray = gray.convertToFormat(QImage.Format_ARGB32_Premultiplied)
        gray.setAlphaChannel(image.convertToFormat(QImage.Format_Alpha8))
    return gray


def chat_jpeg(image):
    """One bounded image, re-encoded to avoid sending EXIF or filesystem data."""
    small = image.scaled(448, 448, Qt.KeepAspectRatio, Qt.SmoothTransformation)
    buffer = QBuffer()
    buffer.open(QIODevice.WriteOnly)
    if not on_white(small).save(buffer, "JPEG", 92):
        raise ValueError("Unable to prepare this photo.")
    return bytes(buffer.data())


def preview_ids(chats):
    return {
        turn["preview"]
        for chat in chats
        for turn in chat
        if re.fullmatch("[0-9a-f]{64}", turn.get("preview", ""))
    }


def preview_path(key):
    return engine.data() / "previews" / (key + ".jpg")


def store_preview(jpeg):
    key = hashlib.sha256(jpeg).hexdigest()
    path = preview_path(key)
    if not path.is_file():
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        f = QSaveFile(str(path))
        if not (
            f.open(QIODevice.WriteOnly)
            and f.setPermissions(QFileDevice.ReadOwner | QFileDevice.WriteOwner)
            and f.write(jpeg) == len(jpeg)
            and f.commit()
        ):
            raise OSError(f.errorString())
    return key


def pictures():
    base = QStandardPaths.writableLocation(QStandardPaths.PicturesLocation)
    return Path(base) if base else Path.home() / "Pictures"


def save_copy(image, source, folder=None, *, tag="zorro"):
    if folder is None:
        folder = pictures() / "Zorro"
    folder.mkdir(parents=True, exist_ok=True)
    for i in range(1, 1001):
        suffix = "" if i == 1 else f"-{i}"
        path = folder / (source.stem[:50] + "-" + tag + suffix + ".png")
        output = QFile(str(path))
        if not output.open(QIODevice.WriteOnly | QIODevice.NewOnly):
            if path.exists() or path.is_symlink():
                continue
            raise OSError(output.errorString())
        if not image.save(output, "PNG") or not output.flush():
            output.remove()
            raise OSError("Could not save the PNG.")
        output.close()
        return path
    raise OSError("Too many copies of this file.")


class Preview(QWidget):
    def __init__(self, image):
        super().__init__()
        self.original = self.image = image
        self.compare = False
        self.setMinimumHeight(96)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)

    def mousePressEvent(self, event):
        self.compare = True
        self.update()

    def mouseReleaseEvent(self, event):
        self.compare = False
        self.update()

    def paintEvent(self, event):
        image = self.original if self.compare else self.image
        size = image.size().scaled(self.size(), Qt.KeepAspectRatio)
        p = QPainter(self)
        p.translate((self.width() - size.width()) // 2, (self.height() - size.height()) // 2)
        p.setClipRect(0, 0, size.width(), size.height())
        if image.hasAlphaChannel():
            p.fillRect(0, 0, size.width(), size.height(), QColor("#27272e"))
            for y in range(0, size.height(), 12):
                for x in range((y // 12 % 2) * 12, size.width(), 24):
                    p.fillRect(x, y, 12, 12, QColor("#3e3e46"))
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        p.drawImage(QRect(QPoint(), size), image)


class PhotoPage(QWidget):
    def __init__(self, app, path, image):
        super().__init__()
        self.app, self.path = app, path
        self.pending = False
        self.dirty = False
        layout = box(self)
        layout.setContentsMargins(14, 8, 14, 10)
        head = box(row=True, gap=8)
        head.addWidget(Icon("back", tr("Back", "Retour"), self.exit))
        head.addWidget(label("photo", 38, light=True), 1)
        self.save = action(tr("save copy", "copie"), self.export, ACCENT, 17)
        self.save.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Fixed)
        self.save.setFixedWidth(94)
        head.addWidget(self.save)
        layout.addLayout(head)
        self.notice = label("", 14, DIM)
        self.notice.setWordWrap(True)
        self.notice.setMinimumHeight(39)
        layout.addWidget(self.notice)
        self.preview = Preview(image)
        layout.addWidget(self.preview, 1)
        self.hint = label(tr("Hold to see original", "Maintenir pour comparer"), 13, DIM)
        self.hint.setAlignment(Qt.AlignCenter)
        self.hint.setFixedHeight(28)
        layout.addWidget(self.hint)
        self.cut = action(tr("Remove background", "Retirer le fond"), self.cutout, ACCENT, 23)
        layout.addWidget(self.cut)
        tools = box(row=True, gap=4)
        layout.addLayout(tools)
        self.buttons = []
        for text, fn in [
            (
                tr("Rotate", "Tourner"),
                lambda: self.edit(self.preview.image.transformed(QTransform().rotate(90))),
            ),
            (tr("Mirror", "Miroir"), lambda: self.edit(self.preview.image.mirrored(True, False))),
            (tr("B&&W", "N&&B"), lambda: self.edit(mono(self.preview.image))),
            (tr("Reset", "Annuler"), self.reset),
        ]:
            btn = action(text, fn, size=17)
            tools.addWidget(btn, 1)
            self.buttons.append(btn)
        self.ask = action(tr("Ask about this photo", "Question sur la photo"), self.attach)
        layout.addWidget(self.ask)
        self.ocr = action(
            tr("Read text from original", "Lire le texte original"),
            lambda: app.read(path, ocr=True),
            DIM,
            16,
        )
        self.ocr.setVisible(bool(ctypes.util.find_library("tesseract")))
        layout.addWidget(self.ocr)
        self.buttons.extend([self.ask, self.ocr, self.save, self.cut])
        self.reset()

    def exit(self):
        if self.pending:
            self.app.send_or_stop()
        else:
            self.app.show_home()

    def reset(self):
        self.edit(self.preview.original, False)

    def edit(self, image, dirty=True):
        self.preview.image = image
        self.preview.update()
        self.dirty = dirty
        self.notice.setText(
            f"{image.width()} × {image.height()}  ·  "
            + ("PNG" if dirty else self.path.suffix[1:].upper())
        )
        self.save.setEnabled(dirty)
        self.hint.setVisible(dirty)

    def work(self, kind, text, fn, success):
        self.pending = True
        self.notice.setText(text)
        for w in self.buttons:
            w.setEnabled(False)

        def done(result):
            self.pending = False
            for w in self.buttons:
                w.setEnabled(True)
            self.save.setEnabled(self.dirty)
            self.notice.setText("")
            if result is not None:
                success(result)

        self.app.run(kind, fn, done)

    def cutout(self):
        self.app.engine.close()
        image = self.preview.image
        self.work(
            "cutout",
            tr("Finding subject…", "Détourage…"),
            lambda j: remove_background(image, j.stop),
            self.edit,
        )

    def export(self):
        image = self.preview.image
        self.work(
            "export",
            tr("Saving…", "Enregistrement…"),
            lambda _: save_copy(image, self.path),
            self.saved,
        )

    def saved(self, path):
        self.notice.setText(tr("Saved to ", "Enregistré dans ") + str(path))
        self.save.setEnabled(False)

    def attach(self):
        self.app.attach_photo(self.path, self.preview.image)


def select_subject(mask, point):
    """Keep the connected foreground at the press, then restore its soft edges."""
    side = 320
    x, y = (int(v * side) for v in point)
    missed = tr("Hold on a clearer subject.", "Maintenez sur un sujet plus distinct.")
    if not (0 <= x < side and 0 <= y < side) or mask[y * side + x] < 128:
        raise ValueError(missed)

    # A zero border lets the flood fill stop at edges without wrapping into another row.
    stride = side + 2
    pixels = bytearray(stride * stride)
    for row in range(side):
        start = (row + 1) * stride + 1
        pixels[start : start + side] = mask[row * side : (row + 1) * side]
    seed = (y + 1) * stride + x + 1
    keep = bytearray(len(pixels))
    keep[seed] = pixels[seed]
    stack = [seed]
    edge = []
    count = 0
    while stack:
        i = stack.pop()
        count += 1
        for j in (i - 1, i + 1, i - stride, i + stride):
            if keep[j] or pixels[j] < 6:
                continue
            keep[j] = pixels[j]
            if pixels[j] >= 128:
                stack.append(j)
            else:
                edge.append(j)
    if count < 64 or count > side * side * 0.98:
        raise ValueError(missed)
    # Only grow through the immediate transition, not a faint bridge to another object.
    for i in edge:
        for j in (i - 1, i + 1, i - stride, i + stride):
            if 6 <= pixels[j] < 128:
                keep[j] = pixels[j]
    data = b"".join(keep[r * stride + 1 : r * stride + 1 + side] for r in range(1, side + 1))
    return QImage(data, side, side, side, QImage.Format_Grayscale8).copy()


def sticker(image, point, stop):
    x, y = point
    if image.pixelColor(int(x * image.width()), int(y * image.height())).alpha() < 32:
        raise ValueError(tr("Hold on the subject.", "Maintenez sur le sujet."))
    mask = predict_mask(image, stop)
    if stop.is_set() or mask is None:
        return None
    alpha = select_subject(mask, point)
    # Crop before upscaling so a small subject does not require another full-size image.
    raw = bytes(alpha.constBits())
    left, top, right, bottom = 320, 320, 0, 0
    for row in range(320):
        line = raw[row * 320 : (row + 1) * 320]
        if line.strip(b"\0"):
            left = min(left, 320 - len(line.lstrip(b"\0")))
            right = max(right, len(line.rstrip(b"\0")))
            top = min(top, row)
            bottom = row + 1
    bounds = (
        QRect(left, top, right - left, bottom - top)
        .adjusted(-2, -2, 2, 2)
        .intersected(alpha.rect())
    )
    sx, sy = image.width() / 320, image.height() / 320
    rect = QRect(
        int(bounds.x() * sx),
        int(bounds.y() * sy),
        max(1, round(bounds.width() * sx)),
        max(1, round(bounds.height() * sy)),
    ).intersected(image.rect())
    cut = image.copy(rect).convertToFormat(QImage.Format_ARGB32_Premultiplied)
    cut.setAlphaChannel(
        alpha.copy(bounds).scaled(rect.size(), Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
    )
    return cut, rect
