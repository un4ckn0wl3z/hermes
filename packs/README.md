# คลังคำแปล (packs)

คำแปลที่ผู้เล่นแชร์ไว้ แยกตามเกม: `packs/<ชื่อเกม>/th.jsonl`

`<ชื่อเกม>` คือชื่อในคลังที่ Hermes แสดงในแท็บ **เกม** (ตัวพิมพ์เล็ก ตัวเลข และ `-` เช่น `elden-ring`)
Hermes โหลดจาก `https://raw.githubusercontent.com/un4ckn0wl3z/hermes/main/packs/<ชื่อเกม>/th.jsonl` (เปลี่ยนได้ในแท็บ การแสดงผล)

## ตัวอย่าง (demo)

[`grand-theft-auto-vi-an-extended-look`](grand-theft-auto-vi-an-extended-look/th.jsonl) — 426 บรรทัด แปลด้วย `gemma4:31b` ระหว่างดูตัวอย่าง GTA VI ([Grand Theft Auto VI: An Extended Look](https://youtu.be/tJbzMqJGH4k)) ใน Hermes

ลองเอง: Hermes → **เกมใหม่** ตั้งชื่อ `Grand Theft Auto VI An Extended Look` → แท็บ **เกม** → **โหลดคลังของเกมนี้จาก repo** → เปิดวิดีโอ (เปิดซับอังกฤษ) เลือกพื้นที่ซับ แล้วกดเริ่ม — บรรทัดที่อยู่ในคลังขึ้นทันทีโดยไม่ต้องเรียก AI

## รูปแบบ

บรรทัดแรกเป็นหัวไฟล์ แล้วบรรทัดละหนึ่ง JSON

```
{"hermes":1,"game":"elden-ring","lang":"th"}
{"src":"Open the gate.","th":"เปิดประตู","human":true}
{"src":"Welcome back, {player}.","th":"ยินดีต้อนรับกลับ {player}","sp":"Melina","by":"gemma3:12b","uses":3}
```

| ช่อง | ความหมาย |
|---|---|
| `src` | ภาษาอังกฤษบนจอ (`{player}` = ชื่อตัวละครของผู้เล่น) |
| `th` | คำแปล |
| `sp` | คนพูด (ไม่ใส่ก็ได้) |
| `by` | แปลด้วยอะไร |
| `human` | คนแปล/แก้เอง — ชนะคำแปลของ AI |
| `uses` | ถูกใช้กี่ครั้ง |

## ส่งคำแปล

1. Hermes → แท็บ **เกม** → **ส่งออกเฉพาะที่ยังไม่แชร์…**
2. รวมกับไฟล์เดิม: `python scripts/check_packs.py --merge packs/<เกม>/th.jsonl ไฟล์ที่ส่งออก.jsonl packs/<เกม>/th.jsonl`
3. ส่ง Pull Request — CI ตรวจรูปแบบให้

## เกมที่ถอดซับภาษาอังกฤษออกมาได้

แปลทั้งเกมล่วงหน้าได้เลย (แนะนำ Ollama `gemma4:31b` ปล่อยรันข้ามคืน):

```
python scripts/hermes_pack.py extract ไฟล์ซับ... -o lines.jsonl
python scripts/hermes_pack.py translate lines.jsonl --game "ชื่อเกมใน Hermes" --context "%APPDATA%\un4ckn0wl3z\Hermes\profiles\<ชื่อเกม>.json"
```

อ่าน .txt .srt .vtt .csv .tsv .json — ไฟล์แบบอื่นให้ AI agent ใช้ skill [`skills/hermes-pack`](../skills/hermes-pack/SKILL.md) แปลงให้ (Claude Code, Codex ฯลฯ อ่าน SKILL.md แล้วทำตามได้)
หยุดกลางทางได้ รันคำสั่งเดิมจะทำต่อ — ได้ `packs/<ชื่อเกม>/th.jsonl` แล้วตรวจ + ส่ง PR ตามข้างบน
