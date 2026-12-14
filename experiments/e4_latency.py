"""E4 回應延遲（端到端）：喚醒 → 喇叭念問題 → 板子錄音上傳 → 筆電 STT/LLM/TTS → 板子喇叭出聲
   用筆電內建麥克風錄音，抓「問題念完」到「機器人喇叭開始出聲」的時間；
   同時記錄序列埠（講完了、上傳完成）與伺服器記錄（聽到、第一句、開始播放）拆解各段。"""
import time, re, os, json
import numpy as np
import h

QS = [  # (問題, 類別)
    ("講個笑話給我聽", "llm"), ("你叫什麼名字", "llm"), ("你喜歡吃什麼", "llm"), ("我今天好累喔", "llm"),
    ("推薦我一部電影", "llm"), ("貓跟狗你比較喜歡哪一個", "llm"), ("晚餐吃什麼好呢", "llm"),
    ("你會唱歌嗎", "llm"), ("為什麼天空是藍色的", "llm"), ("怎麼樣才能早點睡著", "llm"),
    ("我明天要考試好緊張", "llm"), ("你可以做什麼", "llm"), ("週末要做什麼好", "llm"),
    ("你覺得我應該去運動嗎", "llm"), ("今天天氣怎麼樣", "weather"), ("明天會下雨嗎", "weather"),
    ("今天星期幾", "llm"), ("幫我計時二十分鐘", "skill"), ("不用計時了", "skill"), ("今天有什麼行程", "skill"),
]
VOICE = "zh-TW-HsiaoYuNeural"
RATE = "+0%"
SLOG = os.path.join(h.HERE, "server.log")

b = h.Board(); time.sleep(0.5)


def to_idle(timeout=30):
    end = time.monotonic() + timeout; stable = None
    while time.monotonic() < end:
        st = b.state()
        if st in ("S1_IDLE", "S7_OFFLINE"):
            stable = stable or time.monotonic()
            if time.monotonic() - stable > 1.0:
                return True
        else:
            stable = None
            if st == "S2_LISTEN":
                time.sleep(0.6); b.key("x")
            time.sleep(0.5)
        time.sleep(0.1)
    return False


def server_lines(pos):
    with open(SLOG, encoding="utf-8", errors="replace") as f:
        f.seek(pos); return f.read()


def onset(rec, after, until):
    """筆電麥克風錄音中 after 之後第一次「明顯有聲音」的時間（比背景高 15 dB、持續 60 ms）"""
    t, db = rec.env_db(0.02)
    base = np.median(db[(t > after - 1.5) & (t < after - 0.9)]) if np.any((t > after - 1.5) & (t < after - 0.9)) else np.median(db)
    sel = np.where((t > after) & (t < until))[0]
    thr = max(base + 15, -50)
    run = 0
    for k in sel:
        run = run + 1 if db[k] > thr else 0
        if run >= 3:
            return float(t[k - 2] - 0.02), float(base)
    return None, float(base)


QS = QS[:6] + QS[8:9] + QS[14:15] + QS[17:18] + QS[19:20]
clips = {q: h.tts(q, VOICE, RATE) for q, _ in QS}
rows = []
for n, (q, cat) in enumerate(QS):
    to_idle()
    spos = os.path.getsize(SLOG)
    with h.Rec() as rec:
        i = b.mark(); b.key("w")
        b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
        i = b.mark()
        t0, t1 = h.play(clips[q], 0.0)
        r_end = b.wait(r"SR: 講完了|SR: 命中", i, 8)
        r_spk = b.wait(r"-> S6_SPEAK", i, 25)
        r_done = b.wait(r"S6_SPEAK -> ", i, 40)
        time.sleep(0.3)
    ser = b.since(i)
    srv = server_lines(spos)
    on, base = onset(rec, t1 + 0.4, (r_done[0] if r_done else t1 + 30) + 0.5)
    up = re.search(r"上傳完成（(\d+) ms）", "\n".join(l for _, l in ser))
    m_heard = re.search(r"聽到：(.*)（([\d.]+) s）", srv)
    m_first = re.search(r"第一句 \[\w+\]：.*（([\d.]+) s）", srv) or re.search(r"回覆 \[\w+\]：.*（([\d.]+) s，固定回答）", srv)
    m_play = re.search(r"開始播放（([\d.]+) s）", srv)
    row = {"q": q, "cat": cat, "t_end_detect": round(r_end[0] - t1, 3) if r_end else None,
           "end_kind": ("hit" if r_end and "命中" in r_end[1] else "vad") if r_end else None,
           "upload_ms": int(up.group(1)) if up else None,
           "heard": m_heard.group(1) if m_heard else None, "stt_s": float(m_heard.group(2)) if m_heard else None,
           "first_s": float(m_first.group(1)) if m_first else None,
           "play_s": float(m_play.group(1)) if m_play else None,
           "t_s6": round(r_spk[0] - t1, 3) if r_spk else None,
           "onset": round(on - t1, 3) if on else None, "noise_db": round(base, 1)}
    reply = re.search(r"回覆 \[(\w+)\]：(.*)（[\d.]+ s", srv)
    row["emotion"], row["reply"] = (reply.group(1), reply.group(2)) if reply else (None, None)
    rows.append(row)
    print(n, json.dumps(row, ensure_ascii=False), flush=True)
    to_idle()
h.save_json("e4_latency.json", rows)
b.close()
