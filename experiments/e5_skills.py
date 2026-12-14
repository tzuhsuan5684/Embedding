"""E5 技能判斷（A131）正確率：對一組語句檢查是否分到正確的技能、計時秒數是否正確（不經過語言模型）"""
import os, sys, json, shutil, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "server"))
from skills import Skills
from schedule import Schedule

mem = os.path.join(HERE, "mem_test.json")             # 暫存，不動 server/memory.json
if os.path.exists(mem):
    os.remove(mem)
sk = Skills("中壢", 24.9653, 121.2246, memory_file=mem)
sk.schedule = Schedule(sk, os.path.join(HERE, "no_schedule.json"))   # 不存在 → 用預設（空行程）

# (語句, 預期類別, 預期計時秒數)
CASES = [
    ("計時三分鐘", "timer", 180), ("幫我計時五分鐘", "timer", 300), ("計時一分半", "timer", 90),
    ("倒數十秒", "timer", 10), ("計時90秒", "timer", 90), ("幫我定時二十分鐘", "timer", 1200),
    ("一個半小時後提醒我", "timer", 5400), ("計時半分鐘", "timer", 30), ("計時兩分鐘", "timer", 120),
    ("計時十五分鐘", "timer", 900),
    ("取消計時", "timer_stop", 0), ("停止計時", "timer_stop", 0), ("把計時器關掉", "timer_stop", 0),
    ("幫我計時", "timer_ask", 0),
    ("現在幾點", "time", None), ("現在幾點了？", "time", None), ("現在時間是幾點", "time", None),
    ("今天有什麼行程", "agenda", None), ("明天的課表是什麼", "agenda", None), ("我今天要幹嘛", "agenda", None),
    ("我幾點要吃藥", "remind", None),
    ("今天天氣怎麼樣", "weather", None), ("明天會不會下雨", "weather", None), ("外面冷不冷", "weather", None),
    ("要不要帶傘", "weather", None),
    ("我叫小明", "llm", None), ("我是誰", "name", None),
    ("講個笑話", "llm", None), ("你喜歡什麼顏色", "llm", None), ("我今天好累喔", "llm", None),
    ("你可以做什麼", "llm", None), ("推薦我一本書", "llm", None),
]


def classify(r):
    if r.send and r.send.get("type") == "timer":
        return ("timer" if r.send["seconds"] else "timer_stop"), r.send["seconds"]
    if r.reply:
        if "要計時多久" in r.reply: return "timer_ask", 0
        if r.reply.startswith("現在是"): return "time", None
        if r.reply.startswith("你是"): return "name", None
        if r.emotion == "caring": return "remind", None
        return "agenda", None
    if any("天氣" in c for c in r.context): return "weather", None
    return "llm", None


rows = []
for text, cat, sec in CASES:
    t0 = time.perf_counter()
    r = sk.handle(text)
    dt = (time.perf_counter() - t0) * 1000
    got, gsec = classify(r)
    ok = got == cat and (sec is None or gsec == sec)
    rows.append({"text": text, "expect": cat, "sec": sec, "got": got, "gsec": gsec, "ok": ok, "ms": round(dt, 1),
                 "reply": r.reply})
    print("OK " if ok else "XX ", text, cat, sec, "→", got, gsec, f"{dt:.1f} ms", r.reply or "")
print(sum(r["ok"] for r in rows), "/", len(rows))
json.dump(rows, open(os.path.join(HERE, "data", "e5_skills.json"), "w"), ensure_ascii=False, indent=1)
os.remove(mem) if os.path.exists(mem) else None
