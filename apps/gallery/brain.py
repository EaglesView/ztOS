"""The gallery's models: finding the subject of a photo, and finding photos by
what is in them. They run in a process of their own (native/brain.c), started
when there is something to ask, ended when there has not been for a while.
Everything stays on the phone."""

import html
import itertools
import json
import math
import os
import queue
import re
import struct
import subprocess
import threading
import time
from array import array
from pathlib import Path

import pixels

IDLE_S = 45
LOOK = 224


class Brain:
    """One question at a time, the most pressing first. Answers come on this
    object's thread: hand them to the screen's with a signal."""
    URGENT, SOON, SPARE = 0, 1, 5

    def __init__(self, command: list):
        self.command = command
        self.queue: queue.PriorityQueue = queue.PriorityQueue()
        self.count = itertools.count()
        self.process = None
        self.lock = threading.Lock()
        self.closed = False
        threading.Thread(target=self._work, daemon=True, name="brain").start()

    def ask(self, kind: str, data, done, how=SOON, wanted=lambda: True):
        """`data`: the bytes, or a function that makes them (on this thread)."""
        self.queue.put((how, next(self.count), kind, data, done, wanted))

    def _work(self):
        while not self.closed:
            try:
                _, _, kind, data, done, wanted = self.queue.get(timeout=IDLE_S if self.process else None)
            except queue.Empty:
                self._end()
                continue
            if kind == "":
                break
            answer = None
            try:
                if wanted():
                    data = data() if callable(data) else data
                    answer = self._exchange(kind, data) if data is not None else None
            except Exception as error:      # one bad picture must not stop the rest
                print("brain:", error, flush=True)
                self._end()
            if not self.closed:
                done(answer)
        self._end()

    def _exchange(self, kind: str, data: bytes):
        for attempt in (0, 1):
            if self.process is None or self.process.poll() is not None:
                self._end()
                with self.lock:
                    if self.closed:
                        return None
                    self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            p = self.process
            try:
                p.stdin.write(kind.encode() + struct.pack("<I", len(data)) + data)
                p.stdin.flush()
                head = p.stdout.read(4)
                if len(head) == 4:
                    n = struct.unpack("<I", head)[0]
                    answer = p.stdout.read(n)
                    if len(answer) == n:
                        return answer or None
            except (BrokenPipeError, OSError, ValueError):
                pass
            self._end()     # it died: once more with a new one
        return None

    def _end(self):
        with self.lock:
            p, self.process = self.process, None
        if p is not None:
            for pipe in (p.stdin, p.stdout):
                try:
                    pipe.close()
                except OSError:
                    pass
            try:
                p.wait(1)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()

    def close(self):
        self.closed = True
        with self.lock:
            if self.process is not None:
                self.process.kill()
        self.queue.put((-1, -1, "", None, None, None))


# ---- words into numbers (CLIP's own byte-pair code) ------------------------------

def _byte_letters() -> dict:
    plain = [*range(33, 127), *range(161, 173), *range(174, 256)]
    table = {b: chr(b) for b in plain}
    n = 0
    for b in range(256):
        if b not in table:
            table[b] = chr(256 + n)
            n += 1
    return table


class Words:
    PIECES = re.compile(r"'s|'t|'re|'ve|'m|'ll|'d|[^\W\d_]+|\d|(?:[^\s\w]|_)+")

    def __init__(self, vocab: Path, merges: Path):
        self.numbers = json.loads(vocab.read_text(encoding="utf-8"))
        lines = merges.read_text(encoding="utf-8").split("\n")[1:]
        self.rank = {tuple(line.split()): i for i, line in enumerate(lines) if line.count(" ") == 1}
        self.letters = _byte_letters()

    def _pieces(self, word: str) -> list:
        parts = [self.letters[b] for b in word.encode()]
        parts[-1] += "</w>"
        while len(parts) > 1:
            best = min(range(len(parts) - 1), key=lambda i: self.rank.get((parts[i], parts[i + 1]), 1 << 30))
            pair = (parts[best], parts[best + 1])
            if pair not in self.rank:
                break
            out, i = [], 0
            while i < len(parts):
                if i < len(parts) - 1 and (parts[i], parts[i + 1]) == pair:
                    out.append(parts[i] + parts[i + 1])
                    i += 2
                else:
                    out.append(parts[i])
                    i += 1
            parts = out
        return parts

    def encode(self, text: str) -> list:
        text = " ".join(html.unescape(text).lower().split())
        ids = [self.numbers[p] for w in self.PIECES.findall(text) for p in self._pieces(w) if p in self.numbers]
        return [self.numbers["<|startoftext|>"], *ids[:75], self.numbers["<|endoftext|>"]]


# The model learnt from English. These are the everyday words of French photos;
# a word not here goes to it as it is (many are the same, or near enough).
FRENCH = {
    "chat": "cat", "chats": "cats", "chien": "dog", "chiens": "dogs", "cheval": "horse", "oiseau": "bird",
    "poisson": "fish", "vache": "cow", "ours": "bear", "écureuil": "squirrel", "animal": "animal", "lapin": "rabbit",
    "homme": "man", "femme": "woman", "enfant": "child", "enfants": "children", "bébé": "baby", "fille": "girl",
    "garçon": "boy", "gens": "people", "personne": "person", "foule": "crowd", "visage": "face", "main": "hand",
    "plage": "beach", "mer": "sea", "lac": "lake", "rivière": "river", "montagne": "mountain", "forêt": "forest",
    "arbre": "tree", "arbres": "trees", "fleur": "flower", "fleurs": "flowers", "herbe": "grass", "jardin": "garden",
    "neige": "snow", "pluie": "rain", "ciel": "sky", "nuage": "cloud", "nuages": "clouds", "soleil": "sun",
    "coucher": "sunset", "lune": "moon", "nuit": "night", "étoiles": "stars", "hiver": "winter", "automne": "autumn",
    "été": "summer", "maison": "house", "immeuble": "building", "ville": "city", "rue": "street", "pont": "bridge",
    "église": "church", "cuisine": "kitchen", "chambre": "bedroom", "salon": "living room", "bureau": "desk",
    "lit": "bed", "chaise": "chair", "fenêtre": "window", "porte": "door", "plafond": "ceiling", "mur": "wall",
    "voiture": "car", "voitures": "cars", "camion": "truck", "autobus": "bus", "bus": "bus", "avion": "airplane",
    "bateau": "boat", "vélo": "bicycle", "moto": "motorcycle", "téléphone": "phone", "ordinateur": "computer",
    "clavier": "keyboard", "écran": "screen", "télévision": "television", "livre": "book", "papier": "paper",
    "facture": "receipt", "reçu": "receipt", "texte": "text", "affiche": "poster", "panneau": "sign",
    "capture": "screenshot", "nourriture": "food", "repas": "meal", "gâteau": "cake", "pain": "bread", "café": "coffee",
    "bière": "beer", "vin": "wine", "bouteille": "bottle", "verre": "glass", "assiette": "plate", "fruit": "fruit",
    "pomme": "apple", "légumes": "vegetables", "fromage": "cheese", "poutine": "poutine", "rouge": "red",
    "bleu": "blue", "bleue": "blue", "vert": "green", "verte": "green", "jaune": "yellow", "noir": "black",
    "noire": "black", "blanc": "white", "blanche": "white", "rose": "pink", "fête": "party", "anniversaire": "birthday",
    "mariage": "wedding", "chapeau": "hat", "lunettes": "glasses", "chaussures": "shoes", "chemise": "shirt",
    "robe": "dress", "jouet": "toy", "dessin": "drawing", "feu": "fire", "eau": "water", "sur": "on", "dans": "in",
    "avec": "with", "sous": "under", "et": "and", "devant": "in front of", "une": "a", "un": "a", "des": "", "les": "",
    "le": "", "la": "", "de": "", "du": "", "au": "in the", "aux": "in the",
}
_BOTH = {"animal", "bus", "fruit", "rose", "main", "poutine", "sur"}    # say nothing about which language it is


def in_english(text: str) -> str:
    words = text.lower().replace("l'", "").replace("d'", "").split()
    if not any(w in FRENCH and w not in _BOTH for w in words):
        return text
    # "chat" alone is a word of either: of photos, it is the cat
    return " ".join(filter(None, (FRENCH.get(w, w) for w in words)))


# What fits any photo at all: taken away, or a dull picture matches everything.
NEUTRAL = ("a photo", "a photo of something", "a picture", "a photo of a place", "a photo of an object", "a photo of a person")


def ways(text: str) -> tuple:
    """The same thing said three ways: together they are steadier than one."""
    text = in_english(text)
    return f"a photo of {text}", f"a photo of a {text}", text


def meaning(said: list, neutral: list) -> bytes:
    """Rows of numbers for the words, less those that fit anything."""
    rows, plain = [array("f", r) for r in said], [array("f", r) for r in neutral]
    middle = [sum(c) for c in zip(*plain)]
    size = math.sqrt(sum(v * v for v in middle)) or 1.0
    return array("f", [sum(c) / len(rows) - m / size for c, m in zip(zip(*rows), middle)]).tobytes()


# ---- what is in each photo ---------------------------------------------------------

class Index:
    """A row of numbers for each photo, by the photo's key. Kept in one file."""
    HEAD = b"ztgallery1"

    def __init__(self, file):
        self.file = Path(file)
        self.rows: dict = {}
        self.unsaved = 0
        self.lock = threading.Lock()
        try:
            data = self.file.read_bytes()
            if data.startswith(self.HEAD):
                at = len(self.HEAD)
                n = struct.unpack_from("<I", data, at)[0]
                at += 4
                step = 24 + 4 * n
                if n and (len(data) - at) % step == 0:
                    for i in range(at, len(data), step):
                        self.rows[data[i:i + 24].decode("ascii")] = data[i + 24:i + step]
        except (OSError, struct.error, UnicodeError):
            pass

    def add(self, key: str, row: bytes):
        with self.lock:
            self.rows[key] = row
            self.unsaved += 1
        if self.unsaved >= 25:
            self.save()

    def save(self):
        with self.lock:
            rows, self.unsaved = dict(self.rows), 0
        if not rows:
            return
        n = len(next(iter(rows.values())))
        new = self.file.with_suffix(".new")
        new.parent.mkdir(parents=True, exist_ok=True)
        with open(new, "wb") as f:
            f.write(self.HEAD + struct.pack("<I", n // 4))
            for key, row in rows.items():
                if len(row) == n:
                    f.write(key.encode("ascii") + row)
        os.replace(new, self.file)

    def missing(self, photos: list) -> list:
        return [p for p in photos if p.key not in self.rows]

    def keep_only(self, photos: list):
        keys = {p.key for p in photos}
        with self.lock:
            gone = [k for k in self.rows if k not in keys]
            for k in gone:
                del self.rows[k]
            self.unsaved += len(gone)

    def find(self, photos: list, words: bytes, least: float = 0.03, near: float = 0.035) -> tuple:
        """The photos the words (from meaning()) fit, best first; and when there are
        none, the few that come closest (it ranks well even where it is not sure:
        "man", "selfie"), to be shown as no more than that. `least`: how much
        better they must fit than words that say nothing; `near`: how far behind
        the best one still counts. Measured on 100 captioned photos: 30 of 34
        words found something right, 83 % of what was found was right, 69 % of
        what there was was found, and of 20 things in none of them 2 found one."""
        known = [p for p in photos if len(self.rows.get(p.key, b"")) == len(words)]
        if not known:
            return [], []
        scores = pixels.likeness(b"".join(self.rows[p.key] for p in known), len(words) // 4, words)
        best = max(scores)
        order = sorted(zip(scores, known), key=lambda x: x[0], reverse=True)
        if best >= least:
            return [p for s, p in order if s >= max(least, best - near)], []
        return [], [p for s, p in order[:6] if s > 0 and s >= best - 0.012]


# ---- words that are not about what is in it: when, and where it is kept -----------------

MONTHS = [
    ("january", "janvier"), ("february", "février"), ("march", "mars"), ("april", "avril"), ("may", "mai"),
    ("june", "juin"), ("july", "juillet"), ("august", "août"), ("september", "septembre"),
    ("october", "octobre"), ("november", "novembre"), ("december", "décembre")]


def by_date(text: str, photos: list, now: float = None):
    """"december 2026", "yesterday", "hier": those photos. None if the words are
    not (only) a date."""
    words = text.lower().split()
    if not words:
        return None
    today = time.localtime(now if now is not None else time.time())
    day = lambda t: time.localtime(t)[:3]
    noon = time.mktime((*today[:3], 12, 0, 0, 0, 0, -1))
    if text.lower().strip() in ("today", "aujourd'hui"):
        return [p for p in photos if p.when and day(p.when) == today[:3]]
    if text.lower().strip() in ("yesterday", "hier"):
        return [p for p in photos if p.when and day(p.when) == day(noon - 86400)]
    month = year = None
    for w in words:
        hit = next((i for i, names in enumerate(MONTHS, 1) if w in names), None)
        if hit and month is None:
            month = hit
        elif re.fullmatch(r"(19|20)\d\d", w) and year is None:
            year = int(w)
        else:
            return None
    def fits(p):
        t = time.localtime(p.when)
        return p.when and (month is None or t.tm_mon == month) and (year is None or t.tm_year == year)
    return [p for p in photos if fits(p)]
