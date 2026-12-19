# คลังคำแปล (packs)

คำแปลที่ผู้เล่นแชร์ไว้ แยกตามเกม: `packs/<ชื่อเกม>/th.jsonl`

`<ชื่อเกม>` คือชื่อในคลังที่ Hermes แสดงในแท็บ **เกม** (ตัวพิมพ์เล็ก ตัวเลข และ `-` เช่น `elden-ring`)
Hermes โหลดจาก `https://raw.githubusercontent.com/un4ckn0wl3z/hermes/main/packs/<ชื่อเกม>/th.jsonl` (เปลี่ยนได้ในแท็บ การแสดงผล)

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
