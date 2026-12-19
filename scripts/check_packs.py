#!/usr/bin/env python3
"""Checks translation packs: packs/<game>/th.jsonl.

Each file: a header line {"hermes": 1, "game": "<game>", "lang": "th"}, then one JSON object per
line with "src" (English) and "th" (Thai), optional "sp" (speaker), "by", "human", "uses".

  python scripts/check_packs.py packs            check every pack
  python scripts/check_packs.py --merge a b out  merge pack b into a (people's lines and the most
                                                 used win), sorted, into out
"""
import json
import re
import sys
from pathlib import Path

SLUG = re.compile(r"^[a-z0-9\u0e00-\u0e7f]+(-[a-z0-9\u0e00-\u0e7f]+)*$")
THAI = re.compile(r"[\u0e00-\u0e7f]")
MAX_LINE = 2000


def read(path):
    errors, head, lines = [], None, []
    for n, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not raw.strip():
            continue
        try:
            o = json.loads(raw)
        except json.JSONDecodeError as e:
            errors.append(f"{path}:{n}: not JSON ({e})")
            continue
        if not isinstance(o, dict):
            errors.append(f"{path}:{n}: not an object")
            continue
        if "hermes" in o:
            head = o
            continue
        src, th = o.get("src"), o.get("th")
        if not isinstance(src, str) or not src.strip() or not isinstance(th, str) or not th.strip():
            errors.append(f"{path}:{n}: needs \"src\" and \"th\"")
            continue
        if len(src) > MAX_LINE or len(th) > MAX_LINE:
            errors.append(f"{path}:{n}: too long")
            continue
        if not THAI.search(th) and not re.fullmatch(r"[\W\d{}a-zA-Z_]*", th):
            errors.append(f"{path}:{n}: \"th\" has no Thai")
        for k in ("sp", "by"):
            if k in o and not isinstance(o[k], str):
                errors.append(f"{path}:{n}: \"{k}\" must be text")
        lines.append((n, o))
    return head, lines, errors


def key(o):
    return (re.sub(r"\s+", " ", o["src"]).strip().lower(), o.get("sp", "").lower())


def check(root):
    errors = []
    for p in sorted(Path(root).rglob("*.jsonl")):
        game = p.parent.name
        if not SLUG.match(game):
            errors.append(f"{p}: the folder must be the game's slug (lower case, digits, '-')")
        if p.name != "th.jsonl":
            errors.append(f"{p}: the file must be th.jsonl")
        head, lines, errs = read(p)
        errors += errs
        if not head or head.get("hermes") != 1:
            errors.append(f"{p}: the first line must be the header {{\"hermes\":1,...}}")
        seen = {}
        for n, o in lines:
            k = key(o)
            if k in seen:
                errors.append(f"{p}:{n}: the same line as line {seen[k]}")
            seen[k] = n
        print(f"{p}: {len(lines)} lines")
    for e in errors:
        print("error:", e)
    return 1 if errors else 0


def merge(a, b, out):
    ha, la, ea = read(Path(a))
    _, lb, eb = read(Path(b))
    if ea or eb:
        print("\n".join(ea + eb))
        return 1
    best = {}
    for _, o in la + lb:
        k = key(o)
        cur = best.get(k)
        if cur is None or (o.get("human") and not cur.get("human")) or (
            bool(o.get("human")) == bool(cur.get("human")) and o.get("uses", 0) > cur.get("uses", 0)
        ):
            if cur is not None:
                o = dict(o, uses=max(o.get("uses", 0), cur.get("uses", 0)))
            best[k] = o
    head = ha or {"hermes": 1, "game": Path(a).parent.name, "lang": "th"}
    rows = [json.dumps(head, ensure_ascii=False)] + [json.dumps(best[k], ensure_ascii=False) for k in sorted(best)]
    Path(out).write_text("\n".join(rows) + "\n", encoding="utf-8")
    print(f"{out}: {len(best)} lines")
    return 0


if __name__ == "__main__":
    if len(sys.argv) == 5 and sys.argv[1] == "--merge":
        sys.exit(merge(*sys.argv[2:]))
    sys.exit(check(sys.argv[1] if len(sys.argv) > 1 else "packs"))
