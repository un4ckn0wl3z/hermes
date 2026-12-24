#!/usr/bin/env python3
"""Hermes' voice maker: a small local server that keeps VoxCPM2 loaded and turns Thai lines into speech.

Hermes starts it itself (Voice tab → the Python that has `voxcpm`). By hand, or on another PC at home:

    pip install torch torchaudio --index-url https://download.pytorch.org/whl/cu128
    pip install voxcpm
    python hermes_voice.py --host 0.0.0.0 --port 8777

GET  /health → {"ready": bool, "error": str}
POST /tts    {"text", "style", "ref": base64 of the voice sample, "ext": "wav"} → a WAV; 503 while loading.
             A caller that hangs up is dropped, also in the middle of a line (Hermes wants only the newest).
"""
import argparse
import base64
import binascii
import hashlib
import io
import json
import os
import queue
import select
import socket
import sys
import tempfile
import threading
import traceback
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_BODY = 40 * 1024 * 1024
MAX_TEXT = 600


def spoken(text, style):
    """VoxCPM2 takes how to say it in parentheses before the text; none may be left in the text itself."""
    clean = lambda s: " ".join(s.replace("(", " ").replace(")", " ").split())
    text, style = clean(text), clean(style)
    return f"({style}){text}" if style else text


def token_limit(text):
    """6.25 tokens are a second of speech; slow Thai is ~5 letters a second. Stops a voice that rambles on."""
    return 25 + int(len(text) * 6.25 / 5)


def wav_bytes(chunks, rate):
    import numpy as np

    pcm = np.concatenate([np.asarray(c, dtype=np.float32).reshape(-1) for c in chunks])
    pcm = (np.clip(pcm, -1, 1) * 32767).astype("<i2")
    out = io.BytesIO()
    with wave.open(out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())
    return out.getvalue()


class VoxEngine:
    def __init__(self, model):
        from voxcpm import VoxCPM

        self.model = VoxCPM.from_pretrained(model, load_denoiser=False)
        self.rate = self.model.tts_model.sample_rate

    def chunks(self, text, style, ref):
        import torch

        torch.manual_seed(42)  # the same line sounds the same
        yield from self.model.generate_streaming(
            text=spoken(text, style), reference_wav_path=ref, cfg_value=2.0, inference_timesteps=10, max_len=token_limit(text))


class Job:
    def __init__(self, text, style, ref, gone):
        self.text, self.style, self.ref, self.gone = text, style, ref, gone
        self.wav, self.error = None, ""
        self.done = threading.Event()


class State:
    def __init__(self):
        self.jobs = queue.Queue()
        self.ready, self.error = False, ""
        self.samples = tempfile.mkdtemp(prefix="hermes-voice-")

    def sample(self, data, ext):
        ext = ext if ext in ("wav", "flac", "mp3") else "wav"
        path = os.path.join(self.samples, hashlib.sha256(data).hexdigest() + "." + ext)
        if not os.path.exists(path):
            part = f"{path}.{threading.get_ident()}"
            with open(part, "wb") as f:
                f.write(data)
            os.replace(part, path)
        return path

    def run(self, make_engine):
        """Loads the model and speaks, all on the calling thread: torch.compile's graphs stay on the thread that made them."""
        try:
            engine = make_engine()
        except Exception as e:
            traceback.print_exc()
            self.error = f"{type(e).__name__}: {e}"
            return
        self.ready = True
        print("ready", flush=True)
        while True:
            job = self.jobs.get()
            if job is None:
                return
            try:
                out = []
                if not job.gone():
                    for c in engine.chunks(job.text, job.style, job.ref):
                        if job.gone():
                            out = []
                            break
                        out.append(c)
                if out:
                    job.wav = wav_bytes(out, engine.rate)
            except Exception as e:
                traceback.print_exc()
                job.error = f"{type(e).__name__}: {e}"
            job.done.set()


def make_server(host, port, state):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def reply(self, code, body, kind="application/json"):
            if not isinstance(body, bytes):
                body = json.dumps(body, ensure_ascii=False).encode()
            try:
                self.send_response(code)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass  # hung up

        def gone(self):
            try:
                r, _, _ = select.select([self.connection], [], [], 0)
                return bool(r) and self.connection.recv(1, socket.MSG_PEEK) == b""
            except (OSError, ValueError):
                return True

        def do_GET(self):
            if self.path != "/health":
                return self.reply(404, {"error": "not here"})
            self.reply(200, {"ready": state.ready, "error": state.error})

        def do_POST(self):
            self.close_connection = True
            if self.path != "/tts":
                return self.reply(404, {"error": "not here"})
            if self.headers.get("X-Hermes") != "1":  # a web page can't send this without asking: keeps sites off the card
                return self.reply(403, {"error": "X-Hermes header missing"})
            try:
                size = int(self.headers.get("Content-Length", 0))
                if not 0 < size <= MAX_BODY:
                    return self.reply(413, {"error": "too big"})
                o = json.loads(self.rfile.read(size))
                text, style = str(o["text"]).strip()[:MAX_TEXT], str(o.get("style", ""))[:300]
                ref = base64.b64decode(o["ref"], validate=True)
                ext = str(o.get("ext", "wav"))
            except (ValueError, KeyError, TypeError, binascii.Error) as e:
                return self.reply(400, {"error": f"bad request: {e}"})
            if not text or not ref:
                return self.reply(400, {"error": "text and ref are needed"})
            if state.error:
                return self.reply(500, {"error": state.error})
            if not state.ready:
                return self.reply(503, {"error": "loading"})
            job = Job(text, style, state.sample(ref, ext), self.gone)
            state.jobs.put(job)
            job.done.wait()
            if job.wav:
                self.reply(200, job.wav, "audio/wav")
            else:
                self.reply(500, {"error": job.error or "no sound"})

    class Server(ThreadingHTTPServer):
        daemon_threads = True
        allow_reuse_address = os.name != "nt"  # on Windows it would let two servers share the port

    return Server((host, port), Handler)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8777)
    p.add_argument("--model", default="openbmb/VoxCPM2")
    p.add_argument("--with-parent", action="store_true", help="quit when stdin closes (Hermes started it and is gone)")
    a = p.parse_args()
    state = State()
    server = make_server(a.host, a.port, state)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    if a.with_parent:
        def watch():
            while sys.stdin.buffer.read(1):
                pass
            os._exit(0)  # the card's memory is free again at once

        threading.Thread(target=watch, daemon=True).start()
    print(f"loading {a.model} (the first time it is downloaded: several GB)", flush=True)
    try:
        state.run(lambda: VoxEngine(a.model))
        threading.Event().wait()  # it couldn't load: /health says why
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
