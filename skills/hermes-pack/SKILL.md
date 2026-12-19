---
name: hermes-pack
description: Turn English subtitles or dialogue extracted from a game's files (.txt .srt .vtt .csv .tsv .json or any other dump) into a Thai translation pack for Hermes (packs/<game>/th.jsonl), translated with a local LLM — gemma4:31b on Ollama recommended. Use when someone has a game's English text files and wants Hermes to show Thai for them without translating live.
---

# Hermes pack from extracted game text

Hermes shows a Thai line instantly when its pack already has the English line. If a game's English text can be taken out of its files, the whole game can be translated ahead of time — overnight, on a local model — and shared as a pack.

The work is done by `scripts/hermes_pack.py` (Python 3.9+, nothing to install) in this repo. Your job: get the text into a form it reads, give it good context, run it, check the result.

## 1. The game's name

Use the **same name as the game's profile in Hermes** (Play tab). The pack folder is that name's slug: lower case, `a-z 0-9` and Thai, everything else `-` (`Elden Ring: Nightreign` → `elden-ring-nightreign`). The script does this from `--game`.

## 2. English lines → `lines.jsonl`

```
python scripts/hermes_pack.py extract <files...> -o lines.jsonl
```

Reads `.txt` (a line each), `.srt` / `.vtt`, `.csv` / `.tsv` (finds the English and speaker columns by name; else `--text-col`, `--speaker-col`), `.json` (objects with a text key such as `Text` / `en` / `English`, or `{"key": "text"}` maps; else `--json-text-key`, `--json-speaker-key`). `--speaker-colon` for lines written `Name: text`. `--player-token REGEX` if the game writes the player's name some other way than `{player}`, `{PlayerName}`, `<player>`…

**Any other format** (a game's own .loc/.bin dump, XML, YAML, a spreadsheet, several files per language…): look at a sample of it, then write a small converter that outputs `lines.jsonl`, one JSON per line, **in the order the lines are spoken** (order gives the translator its context):

```
{"src": "Hold the gate!", "sp": "Mira"}
{"src": "Start Game"}
```

Only the **English** lines; `sp` only when the file says who speaks. Then run `extract` on that `lines.jsonl` too — it tidies the text the way Hermes reads the screen:

- tags (`<color>`, `<i>`, `[b]`) removed, `\n` becomes a space, spaces collapsed; button names like `[A]` stay
- the player's name becomes `{player}` (Hermes fills in each player's own name)
- numeric placeholders (`{0}`, `%d`, `{count}`) become sample numbers 7, 12, 25…: Hermes matches any number in their place
- lines with other placeholders (`%s`, `{item}`) are **left out**: the screen shows a word Hermes can't know, so the line could never match
- the same line twice becomes one, remembering every speaker

Read what it prints (lines per file, how many were left out and why) and look at 20–30 lines of `lines.jsonl`. Wrong column, IDs instead of text (`menu_start_01`), another language mixed in → fix the options or the converter and run it again.

## 3. Context

Translation quality comes from context. Best: in Hermes, open the game's profile → Game tab → **ข้อมูลเกม** → *ดึงจาก IGDB* then *ให้ AI ช่วยเติม*, check the characters (name, gender m/f) and the glossary, and pass the saved profile:

```
--context "%APPDATA%\un4ckn0wl3z\Hermes\profiles\<game-slug>.json"
```

Or write the same JSON by hand:

```
{"name": "Game", "summary": "setting, story", "notes": "tone, how people talk",
 "characters": [{"name": "Mira", "gender": "f", "notes": "calm captain"}],
 "glossary": [{"en": "Ashen One", "th": "ผู้มอดไหม้"}]}
```

Character names must be written as the files write the speaker, so their gender reaches the translator (ครับ/ค่ะ, ผม/ฉัน).

## 4. Translate — gemma4:31b recommended

```
ollama pull gemma4:31b
python scripts/hermes_pack.py translate lines.jsonl --game "Game" --context profile.json
```

**Recommend `gemma4:31b` on Ollama** (the default) — the project's choice for Thai quality. A pack is made once, ahead of time, so the model's speed doesn't matter the way it does live: use the big model here. On a 16 GB card it doesn't fit whole and spills into system RAM — slower, still fine for a run left overnight. If it's far too slow: `--model` a smaller model, or `--api openai --url … --key … --model …` for an API.

- Lines go 20 at a time (`--batch`), each batch with the 12 lines before it and their Thai (`--before`).
- Stop it any time (Ctrl+C); the same command carries on (progress is kept in `th.jsonl.work`).
- If the pack exists, lines it already has aren't asked again (`--redo` to ask anyway); in the merge, the pack's own lines win.
- A translation is refused and asked once more if it has no Thai, loses `{player}` or changes a number; after that the line is left out and printed.
- The pack doesn't store speakers (`sp`), so every line matches whether or not the player picked a speaker box in Hermes. Lines said by several characters of different genders are asked for in a form that fits anyone.

## 5. Check before sharing

1. `python scripts/check_packs.py packs` — must say no errors.
2. Read a sample: 30 lines spread over the file, every glossary term, a few lines of each main character. Look for: wrong gender particles, names spelled two ways, English left in, menus translated like dialogue.
3. Fix lines in `th.jsonl` directly; mark each line a person fixed with `"human": true` — Hermes and later merges keep it over AI lines.
4. Send `packs/<game-slug>/th.jsonl` as a Pull Request to `un4ckn0wl3z/hermes`.

## If you translate yourself instead of a local model

Same output, same rules: `lines.jsonl` in order, chunks of ~20 with the lines before for context, then write `packs/<slug>/th.jsonl` — first line `{"hermes":1,"game":"<slug>","lang":"th"}`, then `{"src": <exactly the src from lines.jsonl>, "th": "<Thai>", "by": "<your model name>"}` per line. Rules:

- natural spoken Thai that fits on screen; menus and items the way a Thai game writes them
- the speaker's gender and relation to the listener choose pronouns and particles; no speaker or several → neutral, no ครับ/ค่ะ
- keep `{player}`, every number (same order), button names, and the glossary exactly
- no notes, quotes, English or romanisation in `th`

Then step 5.
