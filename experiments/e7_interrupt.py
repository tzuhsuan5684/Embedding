"""E7 打斷功能：機器人說話（S6）時 ① 點螢幕（序列埠 t = EV_TOUCH）② 按 BOOT 鍵（序列埠 w = EV_WAKE）
   ③ 直接喊喚醒詞（從喇叭播）；量狀態切換時間、伺服器取消、板子喇叭停止時間（筆電麥克風）。
   E9 同時量：說話中的 fps、各模組耗時（P）、嘴型同步（L）。"""
import time, re, os, json
import numpy as np
import h

SLOG = os.path.join(h.HERE, "server.log")
Q = h.tts("講一個關於小貓的長故事給我聽", "zh-TW-HsiaoYuNeural")
WAKE = h.tts("咪奇，咪奇", "zh-TW-HsiaoYuNeural", "-15%")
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


def speaker_stop(rec, after):
    """after 之後板子喇叭的聲音最後一次高於背景 15 dB 的時間（= 喇叭停止）"""
    t, db = rec.env_db(0.02)
    base = np.percentile(db, 10)
    loud = np.where((t > after - 0.5) & (db > base + 15))[0]
    return (float(t[loud[-1]]) if len(loud) else None), float(base)


def ask_and_wait_speaking():
    i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
    i = b.mark(); h.play(Q, 0.0)
    r = b.wait(r"-> S6_SPEAK", i, 25)
    return r


rows = []
for mode in ["touch", "boot", "voice"]:
    for k in range(2):
        to_idle()
        spos = os.path.getsize(SLOG)
        with h.Rec() as rec:
            r = ask_and_wait_speaking()
            if not r:
                print("沒進 S6", mode, k); continue
            time.sleep(1.5)                                    # 說到一半
            if b.state() != "S6_SPEAK":
                print("已經講完", mode, k); continue
            i = b.mark()
            if mode == "touch":
                ti = time.monotonic(); b.key("t")
            elif mode == "boot":
                ti = time.monotonic(); b.key("w")
            else:
                t0, t1 = h.play(WAKE, 0.0); ti = t1
            r2 = b.wait(r"S6_SPEAK -> (S\d_\w+)", i, 6)
            time.sleep(2.0)
        srv = open(SLOG, encoding="utf-8", errors="replace").read()[spos:] if False else \
            open(SLOG, "rb").read()[spos:].decode("utf-8", "replace")
        stop, base = speaker_stop(rec, ti)
        row = {"mode": mode, "to": re.search(r"-> (S\d_\w+)", r2[1]).group(1) if r2 else None,
               "t_state": round(r2[0] - ti, 3) if r2 else None,
               "server_cancel": "已取消" in srv,
               "spk_stop": round(stop - ti, 3) if stop and mode != "voice" else None,
               "wake_detected": any("SR: 喚醒" in l for _, l in b.since(i))}
        rows.append(row)
        print(json.dumps(row, ensure_ascii=False), flush=True)
        to_idle()
h.save_json("e7_interrupt.json", rows)

# ── E9：效能（P）、fps、嘴型（L）、記憶體（m）──
def fps_between(i):
    return [float(re.search(r"fps ([\d.]+)", l).group(1)) for _, l in b.since(i) if re.match(r"fps [\d.]+", l)]


def prof(i):
    out = {}
    for _, l in b.since(i):
        m = re.match(r"prof,(\w+),(\d+),([\d.]+)", l)
        if m:
            out[m.group(1)] = (int(m.group(2)), float(m.group(3)))
    return out


perf = {}
to_idle()
b.key("P"); time.sleep(0.5)
i = b.mark(); time.sleep(15); b.key("P"); time.sleep(0.5)
perf["idle"] = {"fps": fps_between(i), "prof": prof(i)}
print("idle", perf["idle"], flush=True)

# 說話中：問一題，進 S6 時 P 歸零 + 開始嘴型記錄，講完再 P
lips = []
for k in range(1):
    to_idle()
    i0 = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i0, 2); time.sleep(1.0)
    i0 = b.mark(); h.play(Q, 0.0)
    if not b.wait(r"-> S6_SPEAK", i0, 25):
        continue
    b.key("P"); time.sleep(0.2)
    i = b.mark(); b.key("L")
    b.wait(r"S6_SPEAK -> ", i, 40)
    b.key("P"); time.sleep(0.5)
    perf[f"speak{k}"] = {"fps": fps_between(i), "prof": prof(i)}
    lips.append([tuple(map(float, l.split(",")[1:])) for _, l in b.since(i) if l.startswith("lip,")])
    print("speak", k, perf[f"speak{k}"], len(lips[-1]), flush=True)
to_idle()
i = b.mark(); b.key("m"); time.sleep(1.0)
perf["mem"] = [l for _, l in b.since(i)]
print("\n".join(perf["mem"]))
h.save_json("e9_perf.json", {"perf": perf, "lips": lips})
b.close()
