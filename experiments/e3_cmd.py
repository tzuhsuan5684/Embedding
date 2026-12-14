"""E3 本機指令辨識率與反應時間：喚醒（序列埠 w = BOOT 鍵）→ 從喇叭念指令 → 看 MultiNet 命中哪個指令"""
import time, random, re
import h

VOICES = ["zh-TW-HsiaoChenNeural", "zh-TW-HsiaoYuNeural", "zh-TW-YunJheNeural", "zh-CN-YunxiNeural"]
CMDS = ["開心一點", "生氣", "睡覺", "起床", "大聲一點", "小聲一點", "安靜", "現在幾點",
        "計時一分鐘", "計時三分鐘", "計時五分鐘", "取消計時"]
REPS = 3
RATE = "-10%"

b = h.Board(); time.sleep(0.5)


def to_idle(timeout=25):
    """回到待機：S2 送 x（逾時），S4–S6 送 t（點螢幕結束），S3／S8 等它演完"""
    end = time.monotonic() + timeout
    stable = None
    while time.monotonic() < end:
        st = b.state()
        if st in ("S1_IDLE", "S7_OFFLINE"):
            if stable is None:
                stable = time.monotonic()
            if time.monotonic() - stable > 1.0:
                return True
        else:
            stable = None
            if st == "S2_LISTEN":
                time.sleep(0.6); b.key("x")
            elif st in ("S4_UPLOAD", "S5_WAIT_REPLY", "S6_SPEAK"):
                b.key("t")
            time.sleep(0.6)
        time.sleep(0.1)
    return False


def get_volume():
    i = b.mark(); b.key("v")
    r = b.wait(r"音量=(\d+)", i, 2)
    return int(re.search(r"音量=(\d+)", r[1]).group(1)) if r else None


vol0 = get_volume()
print("初始音量", vol0, flush=True)
clips = {(c, v): h.tts(c, v, RATE) for c in CMDS for v in VOICES}
cancel_clip = h.tts("取消計時", "zh-TW-HsiaoYuNeural", RATE)
order = [(c, VOICES[(r + CMDS.index(c)) % 4]) for c in CMDS for r in range(REPS)]
random.seed(3); random.shuffle(order)
trials = []
for n, (c, v) in enumerate(order):
    to_idle()
    i = b.mark(); b.key("w")
    if not b.wait(r"-> S2_LISTEN", i, 2):
        print("no S2"); continue
    time.sleep(1.0)                               # 叮咚 + 回音遮蔽
    i = b.mark()
    t0, t1 = h.play(clips[(c, v)], 0.0)
    res = b.wait(r"SR: 命中|SR: 講完了|S2_LISTEN -> S1_IDLE", i, 6)
    rec = {"cmd": c, "voice": v, "result": None, "got": None, "ok": False, "lat": None, "prob": None}
    if res and "命中" in res[1]:
        m = re.search(r'"([^"]*)" prob=([\d.]+)', res[1])
        idm = re.search(r"id=(\d+)", res[1])
        got = None
        a = b.wait(r"本機指令: (\S+)", i, 2)
        if a:
            got = re.search(r"本機指令: (\S+)", a[1]).group(1)
        rec.update(result="hit", got=got, ok=(got == c), lat=round(res[0] - t1, 3),
                   prob=float(m.group(2)) if m else None)
    elif res and "講完了" in res[1]:
        rec.update(result="miss_upload", lat=round(res[0] - t1, 3))
    else:
        rec.update(result="timeout")
    trials.append(rec)
    print(n, c, v, rec["result"], rec["got"], rec["ok"], rec["lat"], rec["prob"], flush=True)
    to_idle()
    if rec["got"] and rec["got"].startswith("計時") and rec["got"] != "取消計時":   # 計時器關掉，免得鬧鈴干擾
        for _ in range(3):
            i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
            h.play(cancel_clip, 0.0)
            if b.wait(r"本機指令: 取消計時", i, 5):
                break
            to_idle()
        to_idle()
h.save_json("e3_cmd.json", {"vol0": vol0, "trials": trials})

# 還原音量
to_idle()
v = get_volume()
for _ in range(30):
    if v is None or v == vol0:
        break
    b.key("+" if v < vol0 else "-"); time.sleep(0.4)
    v = get_volume()
print("音量還原", v, "（原本", vol0, "）")
b.close()
