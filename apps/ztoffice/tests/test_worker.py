"""Run the same file transactions natively or through qemu-aarch64."""

import json
import os
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

HERE = Path(__file__).resolve().parents[1]
WORKER = (
    shlex.split(os.environ["OFFICE_TEST_WORKER"])
    if "OFFICE_TEST_WORKER" in os.environ
    else [HERE / "target/release/ztoffice-worker"]
)


class Session:
    def __init__(self):
        self.p = subprocess.Popen(WORKER, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.rev = 0
        self.count = 0

    def call(self, op, **props):
        self.count += 1
        msg = {"id": self.count, "rev": self.rev, "op": op, **props}
        packet = json.dumps(msg, default=str).encode()
        self.p.stdin.write(len(packet).to_bytes(4, "big") + packet)
        self.p.stdin.flush()
        n = int.from_bytes(self.p.stdout.read(4), "big")
        reply = json.loads(self.p.stdout.read(n))
        assert reply["id"] == self.count
        self.rev = reply.get("rev", self.rev)
        return reply

    def ok(self, *args, **props):
        reply = self.call(*args, **props)
        assert "error" not in reply, reply
        return reply

    def close(self):
        self.p.stdin.close()
        self.p.stdout.close()
        self.p.wait(timeout=5)


class RoundTrips(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.dir = Path(work.name)
        self.draft = self.dir / "draft"

    def start(self):
        s = Session()
        self.addCleanup(s.close)
        return s

    def test_sheet(self):
        s = self.start()
        q = s.ok("open", draft=self.draft, kind="xlsx", sample=True)
        change = {"sheet": q["sheet"], "row": 1, "col": 1, "text": "1500"}

        def total(data):
            return next(c[2] for c in data["cells"] if c[:2] == [5, 1])

        self.assertEqual(total(q), "2055")
        self.assertEqual(total(s.ok("edit", **change)), "2105")
        self.assertTrue(self.draft.exists())
        self.assertIn("error", s.call("edit", rev=0, **change))
        self.assertEqual(total(s.ok("undo")), "2055")
        self.assertEqual(total(s.ok("redo")), "2105")
        copy = self.dir / "Budget.xlsx"
        self.assertFalse(s.ok("save", path=copy)["dirty"])
        self.assertFalse(self.draft.exists())
        before = copy.read_bytes()
        self.assertTrue(s.ok("undo")["dirty"])
        self.assertIn("error", s.call("save", path=copy))
        self.assertEqual(copy.read_bytes(), before)
        re = self.start().ok("open", kind="xlsx", path=copy, draft=self.draft)
        self.assertEqual(total(re), "2105")

    def test_edit_failure_is_atomic(self):
        s = self.start()
        sh = s.ok("open", kind="xlsx", draft=self.dir / "missing" / "draft")["sheet"]
        self.assertIn("error", s.call("edit", sheet=sh, row=1, col=1, text="4"))
        self.assertFalse(s.ok("view")["undo"])
        self.assertEqual(s.rev, 0)

    def test_literals(self):
        s = self.start()
        sh = s.ok("open", kind="xlsx", draft=self.draft)["sheet"]
        for i, v in enumerate(["007", "'=SUM(B1:B5)", "=2+3"]):
            view = s.ok("edit", sheet=sh, row=i, col=0, text=v)
        self.assertEqual([c[2] for c in view["cells"]], ["007", "=SUM(B1:B5)", "5"])

    def test_document(self):
        s = self.start()
        s.ok("open", kind="docx", draft=self.draft)
        s.ok("edit", block=0, text="Document témoin")
        s.ok("append", text="Deuxième paragraphe")
        re = self.start().ok("open", kind="docx", path=self.draft, draft=self.dir / "draft2")
        self.assertEqual([r[0] for r in re["blocks"]], ["Document témoin", "Deuxième paragraphe"])

    def test_docx_split_save_reopen(self):
        s = self.start()
        s.ok("open", kind="docx", draft=self.draft, sample=True)
        edits = [{"block": 0, "text": "Été\nGaspésie"}, {"block": 2, "text": "Plus tard."}]
        applied = s.ok("edit", paragraphs=edits)
        self.assertEqual(applied["blocks"][3][0], "Plus tard.")
        copy = self.dir / "summer.docx"
        s.ok("save", path=copy)
        reopened = self.start().ok("open", kind="docx", path=copy, draft=self.dir / "other")
        self.assertEqual([b[0] for b in reopened["blocks"]], [b[0] for b in applied["blocks"]])
        self.assertIn("error", s.call("edit", paragraphs=edits[::-1]))
        self.assertEqual(s.rev, 1)

    def test_deck(self):
        s = self.start()
        s.ok("open", kind="pptx", sample=True, draft=self.draft)
        s.ok("append", slide=1)
        s.ok("edit", slide=3, shape=0, text="Last slide")
        re = self.start().ok("open", kind="pptx", path=self.draft, draft=self.dir / "draft2")
        self.assertEqual(len(re["slides"]), 4)
        self.assertEqual(re["slides"][3][0][1], "Last slide")
        self.assertEqual(re["slides"][1][0][1], "Morning")

    def test_bad_file(self):
        self.draft.write_bytes(b"broken")
        self.assertIn(
            "error", self.start().call("open", kind="xlsx", path=self.draft, draft=self.dir / "new")
        )

    def test_rich_budget(self):
        path = (
            Path(os.getenv("OEL_DIR", HERE / "../../../../AllTheOnlineTools/oel-studio"))
            / "fixtures/xlsx/rich.xlsx"
        )
        if not path.is_file():
            self.skipTest("set OEL_DIR for the optional upstream integration fixture")
        s = self.start()
        q = s.ok("open", kind="xlsx", draft=self.draft, path=path)
        self.assertEqual(len(q["sheets"]), 2)
        self.assertIn([4, 4], q["hidden"])
        s.ok("edit", sheet=q["sheet"], row=1, col=1, text="1500.5")
        re = self.start().ok("open", kind="xlsx", path=self.draft, draft=self.dir / "draft2")
        self.assertIn("2,335.50", [x[2].split(" ")[0] for x in re["cells"]])
        with ZipFile(path) as before, ZipFile(self.draft) as after:
            for part in ["xl/charts/chart1.xml", "xl/styles.xml", "xl/comments/comment1.xml"]:
                self.assertEqual(before.read(part), after.read(part))


if __name__ == "__main__":
    unittest.main()
