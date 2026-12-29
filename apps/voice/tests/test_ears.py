"""python3 -m unittest discover tests: no microphone, no model, no screen."""

import array
import math
import random
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ears
import phrases


def block(db):
    a = 32768 * 10 ** (db / 20) * math.sqrt(2)
    return array.array("h", (int(max(-32768, min(32767, a * math.sin(i * 0.3)))) for i in range(ears.BLOCK))).tobytes()


class FakeHearing:
    def __init__(self, script):
        self.script, self.n = script, 0

    def add(self, b):
        self.n += 1
        return next((t for n, t in reversed(self.script) if self.n >= n), "")

    def end(self):
        return self.script[-1][1] if self.script else ""


class FakeEars:
    floor, words = -60.0, ["alarm"]

    def __init__(self):
        self.told = []

    def tell(self, kind, data):
        self.told.append((kind, data))


class FakeSpeech:
    def __init__(self, script):
        self.script = script

    def open(self, words=None):
        return FakeHearing(self.script)


def run(levels, script):
    e = FakeEars()
    p = ears.Phrase(e, FakeSpeech(script))
    for n, db in enumerate(levels, 1):
        b = block(db)
        if p.add(0.0, b, ears.measure(b)):
            return n, e.told
    return None, e.told


class Measure(unittest.TestCase):
    def test_levels(self):
        for db in (-60, -30, -10):
            self.assertAlmostEqual(ears.measure(block(db))[0], db, delta=0.5)
        self.assertEqual(ears.measure(block(-20))[2], 0)
        self.assertGreater(ears.measure(block(6))[2], 50)       # cut off
        self.assertEqual(ears.measure(bytes(1600))[0], -96.0)


class Microphone(unittest.TestCase):
    def test_plain_samples(self):
        self.assertIn(" --raw ", ears.MIC)      # else a header, and swapped bytes


class Ends(unittest.TestCase):
    def test_after_the_last_word_and_not_in_a_pause(self):
        levels = [-60] * 20 + [-30] * 12 + [-60] * 8 + [-30] * 12 + [-60] * 60     # a 0.4 s pause
        n, told = run(levels, [(25, "set"), (50, "set an alarm")])
        self.assertEqual(n, 52 + 14)
        self.assertEqual(told[-1][0], "heard")
        self.assertEqual(told[-1][1]["free"], "set an alarm")
        self.assertAlmostEqual(told[-1][1]["voice_db"], -30, delta=1)

    def test_music_ends_by_the_words(self):
        n, told = run([-30] * 400, [(20, "play"), (30, "play some music")])
        self.assertEqual(n, 60)

    def test_nobody(self):
        n, told = run([-60] * 400, [(30, "huh")])
        self.assertEqual((n, told[-1][0]), (160, "nobody"))

    def test_never_longer(self):
        script = [(i * 10, "x " * i) for i in range(1, 60)]
        self.assertEqual(run([-30] * 600, script)[0], 240)


class Phrases(unittest.TestCase):
    def test_each_is_understood_as_written(self):
        for said, keys in phrases.SAY:
            self.assertTrue(phrases.understood(said, keys), said)

    def test_wrong_ones_are_not(self):
        commands = phrases.SAY[:phrases.WHOLE]
        for said, keys in commands:
            for other, _ in commands:
                if other != said and phrases.understood(other, keys):
                    self.fail(f"{other!r} counts as {said!r}")
        self.assertFalse(phrases.understood("set an alarm for eleven thirty", ["alarm", "seven thirty"]))

    def test_errors(self):
        self.assertEqual(phrases.errors("Turn off the wi-fi", "turn off the wi fi"), 0)
        self.assertEqual(phrases.errors("call mom", "call a mum"), 2)
        self.assertEqual(phrases.errors("snooze", ""), 1)

    def test_words_hold_every_phrase(self):
        have = set(phrases.words())
        for said, _ in phrases.SAY:
            self.assertLessEqual(set(phrases.plain(said).split()), have)


if __name__ == "__main__":
    unittest.main()
