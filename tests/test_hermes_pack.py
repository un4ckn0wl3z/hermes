"""Tests for scripts/hermes_pack.py: python -m unittest discover -s tests -p 'test_*.py'"""
import json
import re
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts"))
import hermes_pack  # noqa: E402


class FakeOllama(BaseHTTPRequestHandler):
    calls = []
    drop_once = set()  # English lines left out of the first answer that has them

    def log_message(self, *a):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        FakeOllama.calls.append(body)
        user = body["messages"][-1]["content"]
        part = user.split("Translate:\n", 1)[1]
        items = []
        for m in re.finditer(r"^(\d+)\. (?:\[[^\]]*\] )?(.+)$", part, re.M):
            src = m.group(2)
            if src in FakeOllama.drop_once:
                FakeOllama.drop_once.discard(src)
                continue
            items.append({"i": int(m.group(1)), "th": "ไทย " + src})  # keeps {player} and the numbers
        out = json.dumps({"message": {"content": json.dumps({"t": items}, ensure_ascii=False)}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)


class PackTests(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())

    def write(self, name, text):
        p = self.dir / name
        p.write_text(text, encoding="utf-8")
        return str(p)

    def lines(self, path):
        return [json.loads(x) for x in Path(path).read_text(encoding="utf-8").splitlines() if x.strip()]

    def test_tidy(self):
        t = hermes_pack.tidy
        self.assertEqual(t("<color=#f00>Hello</color>\\nthere")[0], "Hello there")
        self.assertEqual(t("Welcome back, {PlayerName}.")[0], "Welcome back, {player}.")
        self.assertEqual(t("You found {0} gold and {1} gems")[0], "You found 7 gold and 12 gems")
        self.assertEqual(t("Take %s with you")[1], "placeholder")
        self.assertEqual(t("Press [A] to jump")[0], "Press [A] to jump")  # buttons stay
        self.assertEqual(t("...")[1], "no letters")
        self.assertEqual(hermes_pack.slug("Elden Ring: Nightreign"), "elden-ring-nightreign")

    def test_extract_formats(self):
        srt = self.write("a.srt", "1\n00:00:01,000 --> 00:00:02,000\nWe ride\nat dawn.\n\n2\n00:00:03,000 --> 00:00:04,000\n<i>Hold the gate!</i>\n")
        csv_ = self.write("b.csv", "id,speaker,english\n1,Mira,Hold the gate!\n2,Kai,\"Hold the gate!\"\n3,Mira,Thank you.\n")
        js = self.write("c.json", json.dumps({"menu": {"menu_start": "Start Game", "menu_id": "ui_main_01"},
                                              "talk": [{"Speaker": "Kai", "Text": "Ready, {player}?"}]}))
        txt = self.write("d.txt", "Mira: Go now.\n\nInventory\n")
        out = str(self.dir / "lines.jsonl")
        hermes_pack.main(["extract", srt, csv_, js, txt, "-o", out, "--speaker-colon"])
        got = self.lines(out)
        srcs = [o["src"] for o in got]
        self.assertEqual(srcs, ["We ride at dawn.", "Hold the gate!", "Thank you.", "Start Game", "Ready, {player}?", "Go now.", "Inventory"])
        gate = got[1]
        self.assertEqual(gate["sp"], "Mira")
        self.assertEqual(gate["also"], ["Kai"])
        self.assertEqual(got[4]["sp"], "Kai")
        self.assertEqual(got[5]["sp"], "Mira")

    def test_translate(self):
        server = HTTPServer(("127.0.0.1", 0), FakeOllama)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        url = f"http://127.0.0.1:{server.server_port}"
        lines = self.write("lines.jsonl", "\n".join(json.dumps(o) for o in [
            {"src": "Hold the gate!", "sp": "Mira", "also": ["Kai"]},
            {"src": "Thank you.", "sp": "Mira"},
            {"src": "Ready, {player}?", "sp": "Kai"},
            {"src": "You found 7 gold"},
            {"src": "Go now."},
        ]) + "\n")
        ctx = self.write("profile.json", json.dumps({"name": "Test Game", "summary": "A siege.",
                                                     "characters": [{"name": "Mira", "gender": "f"}, {"name": "Kai", "gender": "m"}],
                                                     "glossary": [{"en": "the gate", "th": "ประตูเมือง"}]}))
        out = self.dir / "packs" / "test-game" / "th.jsonl"
        FakeOllama.calls.clear()
        FakeOllama.drop_once = {"Go now."}
        rc = hermes_pack.main(["translate", lines, "--context", ctx, "--out", str(out), "--url", url, "--batch", "3", "--model", "gemma4:31b"])
        self.assertEqual(rc, 0)
        pack = self.lines(out)
        self.assertEqual(pack[0], {"hermes": 1, "game": "test-game", "lang": "th"})
        rows = {o["src"]: o for o in pack[1:]}
        self.assertEqual(len(rows), 5)  # "Go now." came back on the second try
        self.assertEqual(rows["Ready, {player}?"]["th"], "ไทย Ready, {player}?")
        self.assertNotIn("sp", rows["Thank you."])
        self.assertEqual(rows["Thank you."]["by"], "gemma4:31b")
        first = FakeOllama.calls[0]
        self.assertEqual(first["model"], "gemma4:31b")
        self.assertIn("Mira (female)", first["messages"][0]["content"])
        self.assertIn("the gate → ประตูเมือง", first["messages"][0]["content"])
        self.assertIn("[several speakers] Hold the gate!", first["messages"][1]["content"])
        self.assertIn("[Mira (female)] Thank you.", first["messages"][1]["content"])
        self.assertIn("Earlier lines", FakeOllama.calls[1]["messages"][1]["content"])
        self.assertFalse(out.with_name("th.jsonl.work").exists())
        self.assertEqual(hermes_pack.check_packs.check(str(self.dir / "packs")), 0)
        # a second run with a pack already there: the pack's own (human) lines win
        rows["Thank you."].update(th="ขอบใจนะ", human=True)
        out.write_text("".join(json.dumps(o, ensure_ascii=False) + "\n" for o in [pack[0]] + list(rows.values())), encoding="utf-8")
        n = len(FakeOllama.calls)
        hermes_pack.main(["translate", lines, "--context", ctx, "--out", str(out), "--url", url])
        self.assertEqual(len(FakeOllama.calls), n)  # nothing new: nothing asked
        hermes_pack.main(["translate", lines, "--context", ctx, "--out", str(out), "--url", url, "--redo"])
        self.assertGreater(len(FakeOllama.calls), n)
        again = {o["src"]: o for o in self.lines(out)[1:]}
        self.assertEqual(again["Thank you."]["th"], "ขอบใจนะ")
        server.shutdown()
        server.server_close()

    def test_problems(self):
        p = hermes_pack.problem
        self.assertIsNone(p("You found 7 gold", "พบทอง 7 เหรียญ"))
        self.assertEqual(p("You found 7 gold", "พบทองเจ็ดเหรียญ"), "numbers changed")
        self.assertEqual(p("Hi, {player}", "สวัสดี"), "lost {player}")
        self.assertEqual(p("Hello", "こんにちは"), "no Thai")


if __name__ == "__main__":
    unittest.main()
