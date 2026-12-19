#!/usr/bin/env python3
"""Turns English subtitles taken out of a game's files into a Hermes pack (packs/<game>/th.jsonl).

Two steps:

  python scripts/hermes_pack.py extract FILES... -o lines.jsonl
      reads .txt .srt .vtt .csv .tsv .json (or lines.jsonl made by hand / by an AI) and writes
      one line per English line: {"src": ..., "sp": speaker if known}. Tags, line breaks and the
      player's name ({player}) are tidied the way Hermes reads the screen; lines Hermes could
      never match (unknown placeholders like %s) are left out and counted.

  python scripts/hermes_pack.py translate lines.jsonl --game "Elden Ring" [--context profile.json]
      translates with Ollama (default gemma4:31b) or an OpenAI-compatible API, in order, a batch at
      a time with the lines before as context, and writes packs/<game-slug>/th.jsonl. Stop it any
      time: run it again and it carries on. An existing pack is merged; its lines win.

Python 3.9+, nothing to install.
"""
import argparse
import csv
import json
import os
import re
import sys
import time
import unicodedata
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_packs  # noqa: E402

DEFAULT_MODEL = "gemma4:31b"
THAI = re.compile(r"[\u0e00-\u0e7f]")

# ------------------------------------------------------------------ tidying


def slug(name):
    """The pack folder for a game name: the same as Hermes (Memory::slug)."""
    s = unicodedata.normalize("NFKD", name.lower())
    s = re.sub(r"[^a-z0-9\u0e00-\u0e7f]+", "-", s).strip("-")
    return s or "game"


def match_key(text):
    """Roughly Hermes' exact key: two lines with the same key are one line for Hermes."""
    s = unicodedata.normalize("NFKC", text).lower()
    s = s.replace("l", "i").replace("1", "i").replace("|", "i").replace("0", "o")
    return re.sub(r"[^\w?#@]|_", "", s)


PLAYER = re.compile(
    r"\{\s*(player|player_?name|playername|hero|hero_?name|pc_?name|name)\s*\}|<player>|\$player\b|%player%|\[player\]",
    re.I,
)
NUMBER = re.compile(r"\{\s*\d+\s*\}|%\d*\.?\d*[dif]|\{\s*[a-z_]*(count|num|number|amount|value|qty|gold|cost|price)[a-z_]*\s*\}", re.I)
OTHER_PLACEHOLDER = re.compile(r"%\d*\$?[sS@]|\{[^{}\s]{1,40}\}|\$\{[^}]*\}|%[a-z_]+%", re.I)
TAG = re.compile(r"</?[a-zA-Z][^<>]{0,80}>|\[/?(b|i|u|s|color|size|font|url|sprite|link)(=[^\]]*)?\]", re.I)
SAMPLES = ["7", "12", "25", "40", "64", "90", "135", "210"]  # distinct so Hermes can find each one in the Thai


def tidy(text, player_re=PLAYER):
    """Like Hermes' clean(): what the screen would show, or None (and why) when Hermes could never match it."""
    if not isinstance(text, str):
        return None, "not text"
    s = text.replace("\\r\\n", " ").replace("\\n", " ").replace("\r", " ").replace("\n", " ")
    s = TAG.sub("", s)
    s = player_re.sub("{player}", s)
    n = 0

    def number(_):
        nonlocal n
        n += 1
        return SAMPLES[(n - 1) % len(SAMPLES)]

    s = NUMBER.sub(number, s)
    s = s.replace("{player}", "\x00")
    if OTHER_PLACEHOLDER.search(s):
        return None, "placeholder"
    s = s.replace("\x00", "{player}")
    s = re.sub(r"[\u2018\u2019]", "'", s)
    s = re.sub(r"[\u201c\u201d]", '"', s)
    s = re.sub(r"\s+", " ", s).strip()
    if not re.search(r"[A-Za-z]", s):
        return None, "no letters"
    if len(s) > 400:
        return None, "too long for the screen"
    return s, None


def looks_like_an_id(s):
    """Keys and paths in a JSON file, not words on screen: menu_start_01, UI/Title, sfx.hit."""
    s = s.strip()
    if " " in s:
        return False
    if re.search(r"[_/\\.]", s) and not re.search(r"[.!?]$", s):
        return True
    return not re.match(r"[A-Z0-9]", s)  # a single word on screen starts with a capital: "Continue"


# ------------------------------------------------------------------ reading files


def read_txt(path, args):
    for line in Path(path).read_text(encoding="utf-8-sig", errors="replace").splitlines():
        if not line.strip():
            continue
        m = re.match(r"^\s*([A-Z][\w .'-]{0,30}):\s+(.+)$", line) if args.speaker_colon else None
        yield (m.group(2), m.group(1).strip()) if m else (line, "")


def read_subtitles(path, args):
    text = Path(path).read_text(encoding="utf-8-sig", errors="replace").replace("\r", "")
    for block in re.split(r"\n\s*\n", text):
        lines = [ln for ln in block.split("\n") if ln.strip()]
        lines = [ln for ln in lines if not re.match(r"^\d+$", ln.strip()) and "-->" not in ln and not ln.startswith(("WEBVTT", "NOTE", "STYLE"))]
        if not lines:
            continue
        line = " ".join(lines)
        m = re.match(r"^\s*([A-Z][\w .'-]{0,30}):\s+(.+)$", line) if args.speaker_colon else None
        yield (m.group(2), m.group(1).strip()) if m else (line, "")


TEXT_COLS = ["english", "en", "en-us", "en_us", "enus", "text", "source", "string", "line", "dialogue", "value", "subtitle"]
SPEAKER_COLS = ["speaker", "character", "actor", "who", "name", "talker"]


def pick(names, wanted, given):
    if given:
        for n in names:
            if n.lower() == given.lower():
                return n
        raise SystemExit(f"no column {given!r} (columns: {', '.join(names)})")
    low = {n.lower().strip(): n for n in names}
    for w in wanted:
        if w in low:
            return low[w]
    return None


def read_table(path, args):
    raw = Path(path).read_text(encoding="utf-8-sig", errors="replace")
    delim = "\t" if path.lower().endswith(".tsv") else csv.Sniffer().sniff(raw[:4096], ",;\t|").delimiter
    rows = csv.DictReader(raw.splitlines(), delimiter=delim)
    names = rows.fieldnames or []
    tcol = pick(names, TEXT_COLS, args.text_col)
    if not tcol:
        raise SystemExit(f"{path}: which column is the English? use --text-col (columns: {', '.join(names)})")
    scol = pick(names, SPEAKER_COLS, args.speaker_col) if (args.speaker_col or tcol.lower() != "name") else None
    for r in rows:
        yield r.get(tcol) or "", (r.get(scol) or "").strip() if scol else ""


def read_json(path, args):
    data = json.loads(Path(path).read_text(encoding="utf-8-sig", errors="replace"))
    tkeys = [args.json_text_key.lower()] if args.json_text_key else TEXT_COLS
    skeys = [args.json_speaker_key.lower()] if args.json_speaker_key else SPEAKER_COLS

    def walk(o):
        if isinstance(o, dict):
            low = {k.lower(): k for k in o}
            tk = next((low[k] for k in tkeys if k in low and isinstance(o[low[k]], str)), None)
            if tk:
                sk = next((low[k] for k in skeys if k in low and isinstance(o[low[k]], str) and low[k] != tk), None)
                yield o[tk], (o[sk].strip() if sk else "")
                return
            for v in o.values():
                yield from walk(v)
        elif isinstance(o, list):
            for v in o:
                yield from walk(v)
        elif isinstance(o, str) and not args.json_text_key and not looks_like_an_id(o):
            yield o, ""  # {"menu_start": "Start Game"}: the value is the text

    yield from walk(data)


def read_lines_jsonl(path, args):
    for raw in Path(path).read_text(encoding="utf-8-sig").splitlines():
        if raw.strip():
            o = json.loads(raw)
            yield o.get("src", ""), (o.get("sp") or "").strip()


READERS = {".txt": read_txt, ".srt": read_subtitles, ".vtt": read_subtitles, ".csv": read_table, ".tsv": read_table,
           ".json": read_json, ".jsonl": read_lines_jsonl}


def extract(args):
    player_re = re.compile(args.player_token, re.I) if args.player_token else PLAYER
    out, seen, skipped = [], {}, {}
    for f in args.files:
        reader = READERS.get(Path(f).suffix.lower())
        if not reader:
            raise SystemExit(f"{f}: can't read {Path(f).suffix} — convert it to lines.jsonl first (see skills/hermes-pack/SKILL.md)")
        n = 0
        for text, sp in reader(f, args):
            src, why = tidy(text, player_re)
            if src is None:
                skipped[why] = skipped.get(why, 0) + 1
                continue
            k = match_key(src)
            if k in seen:  # the same line again: one entry, every speaker who says it
                e = out[seen[k]]
                if sp and sp not in e["speakers"]:
                    e["speakers"].append(sp)
                continue
            seen[k] = len(out)
            out.append({"src": src, "speakers": [sp] if sp else []})
            n += 1
        print(f"{f}: {n} new lines")
    with open(args.out, "w", encoding="utf-8") as w:
        for e in out:
            o = {"src": e["src"]}
            if e["speakers"]:
                o["sp"] = e["speakers"][0]
                if len(e["speakers"]) > 1:
                    o["also"] = e["speakers"][1:]
            w.write(json.dumps(o, ensure_ascii=False) + "\n")
    print(f"{args.out}: {len(out)} lines" + ("".join(f", skipped {v} ({k})" for k, v in skipped.items())))
    return 0


# ------------------------------------------------------------------ translating

RULES = """You translate the English dialogue, subtitles and text of a video game into natural, spoken Thai for a Thai player.
Rules:
- Translate every numbered line. Reply with JSON only: {"t":[{"i":<number>,"th":"<Thai>"}, ...]} — one item for each line, the same numbers.
- Match how the speaker talks: their gender and how they relate to the listener decide pronouns and particles (ผม/ฉัน/ข้า/เรา, ครับ/ค่ะ/นะ/จ้ะ, or none). Keep each character consistent.
- A line marked (several speakers) or with no speaker: write it so it fits anyone — no ครับ/ค่ะ, no gendered pronoun unless the line needs one.
- Keep {player} exactly as {player} (it becomes the player's name). Keep every number exactly, in the same order.
- Keep the names and terms in the glossary exactly as given. Other names: Thai script the way Thai fans would write them.
- Keep button names and keys ([A], LB, E, Enter) as they are.
- Short, natural lines that fit on screen; menus, items and quests translated the way a Thai game would.
- No notes, no quotes around the Thai, no English, no romanisation."""


def gender_word(g):
    g = (g or "").strip().lower()
    return "male" if g in ("m", "male", "man", "ชาย") else "female" if g in ("f", "female", "woman", "หญิง") else ""


def system_prompt(game, ctx):
    s = RULES + f"\n\nGame: {game}\n"
    if ctx.get("summary", "").strip():
        s += f"Story / setting:\n{ctx['summary'].strip()}\n"
    chars = [c for c in ctx.get("characters", []) if c.get("name", "").strip()]
    if chars:
        s += "Characters:\n"
        for c in chars:
            g = gender_word(c.get("gender"))
            s += f"- {c['name'].strip()}" + (f" ({g})" if g else "") + (f": {c['notes'].strip()}" if c.get("notes", "").strip() else "") + "\n"
    gloss = [g for g in ctx.get("glossary", []) if g.get("en", "").strip()]
    if gloss:
        s += "Glossary (English → Thai):\n" + "".join(f"- {g['en'].strip()} → {g.get('th', '').strip()}\n" for g in gloss)
    if ctx.get("notes", "").strip():
        s += f"Notes:\n{ctx['notes'].strip()}\n"
    return s


def who(line, genders):
    sps = [line.get("sp", "")] + line.get("also", [])
    sps = [s for s in sps if s]
    if not sps:
        return ""
    gs = {genders.get(s.lower(), "") for s in sps}
    if len(sps) > 1 and (len(gs) > 1 or "" in gs):
        return "[several speakers] "
    g = genders.get(sps[0].lower(), "")
    return f"[{sps[0]}" + (f" ({g})" if g else "") + "] "


SCHEMA = {
    "type": "object",
    "properties": {"t": {"type": "array", "items": {"type": "object", "properties": {"i": {"type": "integer"}, "th": {"type": "string"}},
                                                     "required": ["i", "th"]}}},
    "required": ["t"],
}


def post(url, body, key, timeout):
    req = urllib.request.Request(url, data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    if key:
        req.add_header("Authorization", f"Bearer {key}")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        msg = e.read().decode(errors="replace")
        try:
            msg = json.loads(msg).get("error", msg)
            msg = msg.get("message", msg) if isinstance(msg, dict) else msg
        except (ValueError, AttributeError):
            pass
        raise RuntimeError(f"HTTP {e.code}: {msg}") from None


def ask(args, system, user):
    if args.api == "ollama":
        base = (args.url or "http://127.0.0.1:11434").rstrip("/")
        body = {"model": args.model, "stream": False, "keep_alive": "30m", "think": False, "format": SCHEMA,
                "options": {"num_ctx": args.num_ctx, "temperature": 0.3},
                "messages": [{"role": "system", "content": system}, {"role": "user", "content": user}]}
        try:
            r = post(base + "/api/chat", body, args.key, args.timeout)
        except RuntimeError as e:
            if "think" not in str(e).lower():
                raise
            body.pop("think")
            r = post(base + "/api/chat", body, args.key, args.timeout)
        return r.get("message", {}).get("content", "")
    base = (args.url or "https://api.openai.com/v1").rstrip("/")
    body = {"model": args.model, "temperature": 0.3, "response_format": {"type": "json_object"},
            "messages": [{"role": "system", "content": system}, {"role": "user", "content": user}]}
    r = post(base + "/chat/completions", body, args.key or os.environ.get("OPENAI_API_KEY", ""), args.timeout)
    return r["choices"][0]["message"]["content"]


def read_answer(text):
    text = re.sub(r"<think>.*?</think>", "", text, flags=re.S)
    a, b = text.find("{"), text.rfind("}")
    if a < 0 or b < a:
        return {}
    try:
        items = json.loads(text[a:b + 1]).get("t", [])
    except (ValueError, AttributeError):
        return {}
    out = {}
    for it in items if isinstance(items, list) else []:
        if isinstance(it, dict) and isinstance(it.get("i"), int) and isinstance(it.get("th"), str):
            th = re.sub(r"^\[[^\]]{1,40}\]\s*", "", it["th"].strip()).strip().strip('"“”')
            if th:
                out[it["i"]] = th
    return out


def problem(src, th):
    """Why a translation can't go in the pack, or None."""
    if not THAI.search(th) and not re.fullmatch(r"[\W\d{}a-zA-Z_]*", th):
        return "no Thai"
    if "{player}" in src and th.count("{player}") != src.count("{player}"):
        return "lost {player}"
    if re.findall(r"\d+", src.replace("{player}", "")) != re.findall(r"\d+", th.replace("{player}", "")):
        return "numbers changed"
    return None


def translate(args):
    lines = [json.loads(x) for x in Path(args.lines).read_text(encoding="utf-8").splitlines() if x.strip()]
    ctx = json.loads(Path(args.context).read_text(encoding="utf-8")) if args.context else {}
    game = args.game or ctx.get("name") or ""
    if not game:
        raise SystemExit("which game? --game \"Name\" (the same name as the game in Hermes)")
    out = Path(args.out or f"packs/{slug(game)}/th.jsonl")
    out.parent.mkdir(parents=True, exist_ok=True)
    work = out.with_name(out.name + ".work")  # what's done so far: carry on after a stop
    done = {}
    if work.exists():
        for raw in work.read_text(encoding="utf-8").splitlines():
            if raw.strip():
                o = json.loads(raw)
                done[o["src"]] = o["th"]
    if out.exists() and not args.redo:  # lines the pack already has: not asked again
        have = {match_key(o["src"]) for _, o in check_packs.read(out)[1]}
        for ln in lines:
            if match_key(ln["src"]) in have:
                done.setdefault(ln["src"], None)
    genders = {c["name"].strip().lower(): gender_word(c.get("gender")) for c in ctx.get("characters", []) if c.get("name")}
    system = system_prompt(game, ctx)
    todo = [i for i, ln in enumerate(lines) if ln["src"] not in done]
    print(f"{game} → {out}: {len(lines)} lines, {len(lines) - len(todo)} done before, {len(todo)} to go, {args.api} {args.model}")
    tries, errors = {}, 0
    started, count = time.time(), 0
    queue = list(todo)
    with open(work, "a", encoding="utf-8") as w:
        while queue:
            batch, rest = queue[:args.batch], queue[args.batch:]
            before = [i for i in range(max(0, batch[0] - args.before), batch[0]) if done.get(lines[i]["src"])]
            user = ""
            if before:
                user += "Earlier lines (already translated, for context):\n" + "".join(
                    f"{who(lines[i], genders)}{lines[i]['src']} → {done[lines[i]['src']]}\n" for i in before) + "\n"
            user += "Translate:\n" + "".join(f"{n + 1}. {who(lines[i], genders)}{lines[i]['src']}\n" for n, i in enumerate(batch))
            try:
                got = read_answer(ask(args, system, user))
                errors = 0
            except Exception as e:  # noqa: BLE001 — a network or server error: wait, then the same batch again
                errors += 1
                print(f"  error: {e}", file=sys.stderr)
                if errors >= 3:
                    raise SystemExit("stopped: the translator keeps failing — fix it and run again to carry on")
                time.sleep(5)
                continue
            again = []
            for n, i in enumerate(batch):
                th = got.get(n + 1)
                why = problem(lines[i]["src"], th) if th else "missing"
                if why:
                    tries[i] = tries.get(i, 0) + 1
                    if tries[i] < 2:
                        again.append(i)  # once more, with the next batch
                    else:
                        print(f"  left out ({why}): {lines[i]['src']}", file=sys.stderr)
                    continue
                done[lines[i]["src"]] = th
                w.write(json.dumps({"src": lines[i]["src"], "th": th}, ensure_ascii=False) + "\n")
                count += 1
            w.flush()
            queue = again + rest
            rate = count / max(time.time() - started, 1e-6)
            print(f"  {len(done)}/{len(lines)}" + (f"  {rate * 60:.0f} lines/min" if count else ""), flush=True)
    rows = [{"hermes": 1, "game": slug(game), "lang": "th"}]
    for ln in lines:
        if done.get(ln["src"]):
            rows.append({"src": ln["src"], "th": done[ln["src"]], "by": args.model})
    new = out.with_name(out.name + ".new")
    new.write_text("".join(json.dumps(r, ensure_ascii=False) + "\n" for r in rows), encoding="utf-8")
    if out.exists():
        rc = check_packs.merge(str(out), str(new), str(out))  # the pack's own lines win
        new.unlink()
        if rc:
            return rc
    else:
        new.replace(out)
    print(f"{out}: done — {len(done)} of {len(lines)} lines translated" + (f", {len(lines) - len(done)} left out" if len(done) < len(lines) else ""))
    print("check it:  python scripts/check_packs.py packs")
    if len(done) == len(lines):
        work.unlink(missing_ok=True)
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("extract", help="game files → lines.jsonl")
    e.add_argument("files", nargs="+")
    e.add_argument("-o", "--out", default="lines.jsonl")
    e.add_argument("--text-col", help="CSV/TSV column with the English")
    e.add_argument("--speaker-col", help="CSV/TSV column with the speaker")
    e.add_argument("--json-text-key", help="JSON key holding the English (default: guessed)")
    e.add_argument("--json-speaker-key", help="JSON key holding the speaker")
    e.add_argument("--speaker-colon", action="store_true", help="lines look like 'Name: text'")
    e.add_argument("--player-token", help="regex for the game's player-name placeholder (default: {player}, {PlayerName}, <player>…)")
    t = sub.add_parser("translate", help="lines.jsonl → packs/<game>/th.jsonl")
    t.add_argument("lines")
    t.add_argument("--game", help="the game's name as in Hermes (sets the pack folder)")
    t.add_argument("--context", help="a Hermes game profile (%%APPDATA%%\\un4ckn0wl3z\\Hermes\\profiles\\<game>.json) or the same JSON by hand")
    t.add_argument("--out", help="default packs/<game-slug>/th.jsonl")
    t.add_argument("--api", choices=["ollama", "openai"], default="ollama")
    t.add_argument("--url", help="default http://127.0.0.1:11434 (ollama) or https://api.openai.com/v1")
    t.add_argument("--key", help="API key (openai: or OPENAI_API_KEY)")
    t.add_argument("--model", default=DEFAULT_MODEL)
    t.add_argument("--batch", type=int, default=20, help="lines per request")
    t.add_argument("--before", type=int, default=12, help="earlier lines sent as context")
    t.add_argument("--redo", action="store_true", help="also translate lines the pack already has (the pack's own still win)")
    t.add_argument("--num-ctx", type=int, default=8192)
    t.add_argument("--timeout", type=int, default=600)
    a = p.parse_args(argv)
    return extract(a) if a.cmd == "extract" else translate(a)


if __name__ == "__main__":
    sys.exit(main())
