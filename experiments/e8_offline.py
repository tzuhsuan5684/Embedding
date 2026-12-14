"""E8 斷線處理：
  a. 待機時關掉筆電伺服器 → 板子多久發現、進入離線；重開伺服器 → 多久自動重連
  b. 等回覆（S5）時關掉伺服器 → 多久離開 S5
  c. 等回覆時伺服器當掉（SIGSTOP，連線還在但不回應）→ 逾時機制
  d. 伺服器關著時：本機指令還能不能用、一般問題的處理
  e. 板子 Wi-Fi 真的斷開（序列埠 n = WiFi.disconnect()）→ 離線；再 n 重連 → 多久恢復"""
import time, re, os, json, signal, subprocess
import h

S = h.HERE
SRV_DIR = os.path.join(S, "..", "server")   # 建議先在設定網頁關掉作息提醒，免得測試中被打斷
PY = os.environ.get("SERVER_PY", os.path.join(SRV_DIR, ".venv", "bin", "python"))
SLOG = os.path.join(S, "server.log")
b = h.Board(); time.sleep(0.5)
Q = h.tts("講個笑話給我聽", "zh-TW-HsiaoYuNeural")
CMD = h.tts("開心一點", "zh-TW-HsiaoYuNeural", "-10%")
proc = None


def pid():
    return int(open(os.path.join(S, "server.pid")).read())


def stop_server(sig=signal.SIGTERM):
    os.kill(pid(), sig)


def start_server():
    """回傳 (啟動時間, 伺服器開始 listen 的時間)"""
    global proc
    pos = os.path.getsize(SLOG)
    t = time.monotonic()
    log = open(SLOG, "a")
    proc = subprocess.Popen([PY, "-u", "server.py", "--save-audio", os.path.join(S, "rec"), "--web-port", "0"],
                            cwd=SRV_DIR, stdout=log, stderr=subprocess.STDOUT)
    open(os.path.join(S, "server.pid"), "w").write(str(proc.pid))
    while time.monotonic() - t < 90:
        if b"server listening" in open(SLOG, "rb").read()[pos:]:
            break
        time.sleep(0.05)
    return t, time.monotonic()


def wait_server_dead():
    for _ in range(100):
        try:
            os.kill(pid(), 0)
        except ProcessLookupError:
            return
        time.sleep(0.05)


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
            elif st in ("S4_UPLOAD", "S5_WAIT_REPLY", "S6_SPEAK"):
                b.key("t")
            time.sleep(0.5)
        time.sleep(0.1)
    return False


def first(i, pat, timeout):
    r = b.wait(pat, i, timeout)
    return r


res = {"a": [], "b": [], "c": [], "d": {}, "e": []}

# a. 待機時關伺服器、再重開
for k in range(1):
    to_idle(); time.sleep(2)
    i = b.mark(); tk = time.monotonic(); stop_server(); wait_server_dead()
    r_ws = first(i, r"WS: 與筆電斷線", 15)
    r_off = first(i, r"-> S7_OFFLINE", 15)
    time.sleep(3)
    i2 = b.mark()
    t_start, t_listen = start_server()
    r_con = first(i2, r"WS: 已連上筆電", 40)
    r_up = first(i2, r"S7_OFFLINE -> |S1_IDLE -> S3_LOCAL_ACT", 40)
    row = {"detect_ws": round(r_ws[0] - tk, 3) if r_ws else None,
           "to_offline": round(r_off[0] - tk, 3) if r_off else None,
           "server_boot": round(t_listen - t_start, 2),
           "reconnect_after_listen": round(r_con[0] - t_listen, 3) if r_con else None,
           "back_online_after_listen": round(r_up[0] - t_listen, 3) if r_up else None}
    res["a"].append(row); print("a", row, flush=True)
    time.sleep(3)

# b. S5 等回覆時關伺服器
for k in range(1):
    to_idle(); time.sleep(1)
    i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
    i = b.mark(); h.play(Q, 0.0)
    r5 = b.wait(r"-> S5_WAIT_REPLY", i, 10)
    if not r5:
        print("b: 沒進 S5"); continue
    tk = time.monotonic(); stop_server(); wait_server_dead()
    r = b.wait(r"S5_WAIT_REPLY -> (S\d_\w+)|S6_SPEAK -> (S\d_\w+)", i, 15)
    row = {"t": round(r[0] - tk, 3) if r else None, "to": re.search(r"-> (S\d_\w+)", r[1]).group(1) if r else None}
    res["b"].append(row); print("b", row, flush=True)
    time.sleep(2); start_server(); b.wait(r"WS: 已連上筆電", b.mark(), 30); time.sleep(4)

# c. S5 時伺服器卡住（SIGSTOP）
for k in range(1):
    to_idle(); time.sleep(1)
    i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
    i = b.mark(); h.play(Q, 0.0)
    r4 = b.wait(r"-> S4_UPLOAD", i, 10)
    if not r4:
        print("c: 沒進 S4"); continue
    tk = time.monotonic(); stop_server(signal.SIGSTOP)
    r = b.wait(r"S5_WAIT_REPLY -> (S\d_\w+)|S4_UPLOAD -> S1|S6_SPEAK -> (S\d_\w+)", i, 30)
    r_ws = b.wait(r"WS: 與筆電斷線", i, 30)
    row = {"t": round(r[0] - tk, 3) if r else None, "to": re.search(r"-> (S\d_\w+)", r[1]).group(1) if r else None,
           "ws_drop": round(r_ws[0] - tk, 3) if r_ws else None,
           "lines": [l for _, l in b.since(i) if "->" in l or "WS" in l][:12]}
    res["c"].append(row); print("c", row, flush=True)
    stop_server(signal.SIGCONT); time.sleep(1)
    stop_server(); wait_server_dead(); time.sleep(1)
    start_server(); b.wait(r"WS: 已連上筆電", b.mark(), 30); time.sleep(4)

# d. 伺服器關著：本機指令、一般問題
to_idle(); stop_server(); wait_server_dead(); b.wait(r"-> S7_OFFLINE", b.mark(), 10); time.sleep(4)
hits = []
for k in range(3):
    to_idle()
    i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
    i = b.mark(); t0, t1 = h.play(CMD, 0.0)
    r = b.wait(r"本機指令: (\S+)|SR: 講完了|S2_LISTEN -> S1", i, 6)
    hits.append(r[1] if r else None); print("d cmd", r and r[1], flush=True)
q_rows = []
for k in range(1):
    to_idle()
    i = b.mark(); b.key("w"); b.wait(r"-> S2_LISTEN", i, 2); time.sleep(1.0)
    i = b.mark(); t0, t1 = h.play(Q, 0.0)
    r = b.wait(r"S2_LISTEN -> (S\d_\w+)", i, 10)
    q_rows.append({"to": re.search(r"-> (S\d_\w+)", r[1]).group(1) if r else None,
                   "t": round(r[0] - t1, 3) if r else None}); print("d q", q_rows[-1], flush=True)
res["d"] = {"cmd": hits, "q": q_rows}
start_server(); b.wait(r"WS: 已連上筆電", b.mark(), 30); time.sleep(4)

# e. Wi-Fi 斷開／重連
for k in range(1):
    to_idle(); time.sleep(2)
    i = b.mark(); tk = time.monotonic(); b.key("n")
    r_off = b.wait(r"-> S7_OFFLINE", i, 15)
    time.sleep(5)
    i2 = b.mark(); tr = time.monotonic(); b.key("n")
    r_ws = b.wait(r"WS: 已連上筆電", i2, 40)
    r_up = b.wait(r"S7_OFFLINE -> |S1_IDLE -> S3_LOCAL_ACT", i2, 40)
    row = {"to_offline": round(r_off[0] - tk, 3) if r_off else None,
           "ws_back": round(r_ws[0] - tr, 3) if r_ws else None,
           "online": round(r_up[0] - tr, 3) if r_up else None,
           "lines": [l for _, l in b.since(i) if ("WiFi" in l or "WS" in l or "->" in l)][:14]}
    res["e"].append(row); print("e", row, flush=True)
    time.sleep(3)
h.save_json("e8_offline.json", res)
b.close()
