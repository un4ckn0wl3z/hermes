"""The voice server without the model: a made-up engine speaks a tone."""
import base64
import http.client
import importlib.util
import io
import json
import pathlib
import socket
import threading
import time
import unittest
import wave

spec = importlib.util.spec_from_file_location("hermes_voice", pathlib.Path(__file__).parent.parent / "scripts" / "hermes_voice.py")
hv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hv)

try:
    import numpy  # noqa: F401
    HAVE_NUMPY = True
except ImportError:
    HAVE_NUMPY = False


class Tone:
    rate = 48000

    def __init__(self):
        self.asked, self.made = [], 0

    def chunks(self, text, style, ref):
        self.asked.append((text, style, pathlib.Path(ref).read_bytes()))
        for _ in range(200 if text == "long" else 2):
            self.made += 1
            if text == "long":
                time.sleep(0.01)
            yield [0.5] * 4800


class VoiceServer(unittest.TestCase):
    def setUp(self):
        self.engine, self.state = Tone(), hv.State()
        self.server = hv.make_server("127.0.0.1", 0, self.state)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def tearDown(self):
        self.state.jobs.put(None)
        self.server.shutdown()
        self.server.server_close()

    def load(self):
        threading.Thread(target=self.state.run, args=(lambda: self.engine,), daemon=True).start()
        while not self.state.ready:
            time.sleep(0.005)

    def body(self, text="ไปกันเถอะ", **kw):
        return json.dumps({"text": text, "style": "slow", "ref": base64.b64encode(b"voice").decode(), **kw})

    def ask(self, body, headers={"X-Hermes": "1"}):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.request("POST", "/tts", body.encode(), headers)
        r = c.getresponse()
        return r.status, r.read()

    def test_text(self):
        self.assertEqual(hv.spoken("(เบาๆ) ไปเถอะ", "slow (low)"), "(slow low)เบาๆ ไปเถอะ")
        self.assertEqual(hv.spoken("ไป", ""), "ไป")

    def test_refusals(self):
        self.assertEqual(self.ask(self.body())[0], 503)  # still loading
        self.assertEqual(self.ask(self.body(), {})[0], 403)
        self.assertEqual(self.ask("{}")[0], 400)
        self.assertEqual(self.ask(self.body(ref="***"))[0], 400)

    def test_load_error_is_told(self):
        def broken():
            raise RuntimeError("no card")

        self.state.run(broken)
        code, out = self.ask(self.body())
        self.assertEqual(code, 500)
        self.assertIn(b"no card", out)

    @unittest.skipUnless(HAVE_NUMPY, "numpy")
    def test_speaks(self):
        self.load()
        code, out = self.ask(self.body())
        self.assertEqual(code, 200)
        with wave.open(io.BytesIO(out)) as w:
            self.assertEqual((w.getframerate(), w.getnframes()), (48000, 9600))
        self.assertEqual(self.engine.asked, [("ไปกันเถอะ", "slow", b"voice")])

    @unittest.skipUnless(HAVE_NUMPY, "numpy")
    def test_hanging_up_stops_the_line(self):
        self.load()
        s = socket.create_connection(("127.0.0.1", self.port))
        b = self.body("long").encode()
        s.sendall(b"POST /tts HTTP/1.1\r\nHost: x\r\nX-Hermes: 1\r\nContent-Length: %d\r\n\r\n" % len(b) + b)
        while not self.engine.made:
            time.sleep(0.005)
        s.close()
        self.assertEqual(self.ask(self.body())[0], 200)
        self.assertLess(self.engine.made, 100)


if __name__ == "__main__":
    unittest.main()
