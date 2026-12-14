"""整理各實驗 json → summary.json + 圖（PNG）"""
import json, os, statistics as st
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "fig"); os.makedirs(OUT, exist_ok=True)
plt.rcParams.update({"font.family": "PingFang TC", "font.size": 10, "axes.spines.top": False,
                     "axes.spines.right": False, "axes.edgecolor": "#999999", "axes.labelcolor": "#191919",
                     "xtick.color": "#444444", "ytick.color": "#444444"})
BLUE, ORANGE, AQUA, YELLOW, MAG = "#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac"


def J(n):
    p = os.path.join(HERE, "data", n)
    return json.load(open(p, encoding="utf-8")) if os.path.exists(p) else None


S = {}
# ── E1 喚醒 ──
e1 = J("e1_wake.json")
if e1:
    rows = []
    for d in ["50 cm", "1 m", "2 m", "3 m"]:
        for p in ["A 連續快念", "B 自然停頓"]:
            t = [x for x in e1 if x["dist"] == d and x["phrase"] == p]
            if not t:
                continue
            ok = [x for x in t if x["ok"]]
            rows.append({"dist": d, "phrase": p, "n": len(t), "ok": len(ok),
                         "lat": st.mean(x["lat"] for x in ok) if ok else None,
                         "prob": st.mean(x["prob"] for x in ok) if ok else None})
    voices = {}
    for x in e1:
        if x["phrase"].startswith("B"):
            v = voices.setdefault(x["voice"], [0, 0]); v[0] += x["ok"]; v[1] += 1
    S["e1"] = {"rows": rows, "voices": voices}
    b = [r for r in rows if r["phrase"].startswith("B")]
    fig, ax = plt.subplots(figsize=(5.2, 2.6), dpi=200)
    xs = [r["dist"] for r in b]; ys = [100 * r["ok"] / r["n"] for r in b]
    ax.bar(xs, ys, width=0.5, color=BLUE)
    for x, y, r in zip(xs, ys, b):
        ax.text(x, y + 2, f"{y:.0f}%（{r['ok']}/{r['n']}）", ha="center", fontsize=9, color="#191919")
    ax.axhline(90, color="#999999", lw=1, ls="--"); ax.text(3.45, 101, "虛線：目標 90%", fontsize=8, color="#666666", ha="right")
    ax.set_ylim(0, 110); ax.set_ylabel("喚醒成功率（%）"); ax.set_xlabel("距離（1–3 m 以降低播放音量模擬）")
    ax.yaxis.grid(True, color="#e5e5e5"); ax.set_axisbelow(True)
    fig.tight_layout(); fig.savefig(os.path.join(OUT, "wake.png")); plt.close(fig)

e2 = J("e2_falsewake.json")
if e2:
    S["e2"] = e2

# ── E3 指令 ──
e3 = J("e3_cmd.json")
if e3:
    tr = e3["trials"]; per = {}
    for x in tr:   # 「現在幾點」命中後交給筆電念時間（不印「本機指令」），序列埠記錄確認為 id=7
        if x["cmd"] == "現在幾點" and x["result"] == "hit" and x["got"] is None:
            x["got"], x["ok"] = "現在幾點", True
    for x in tr:
        p = per.setdefault(x["cmd"], {"n": 0, "ok": 0, "wrong": 0, "miss": 0, "lat": []})
        p["n"] += 1
        if x["ok"]:
            p["ok"] += 1; p["lat"].append(x["lat"])
        elif x["result"] == "hit":
            p["wrong"] += 1
        else:
            p["miss"] += 1
    S["e3"] = {"per": per, "n": len(tr), "ok": sum(x["ok"] for x in tr),
               "wrong": sum(x["result"] == "hit" and not x["ok"] for x in tr),
               "lat": st.mean(x["lat"] for x in tr if x["ok"]) if any(x["ok"] for x in tr) else None,
               "lat_max": max((x["lat"] for x in tr if x["ok"]), default=None),
               "wrong_list": [(x["cmd"], x["got"]) for x in tr if x["result"] == "hit" and not x["ok"]]}

# ── E4 延遲 ──
e4 = J("e4_latency.json")
if e4:
    S["e4"] = e4
    ok = [r for r in e4 if r["play_s"] is not None and r["t_end_detect"] and r["upload_ms"]]
    for r in ok:
        r["total"] = r["t_end_detect"] + r["upload_ms"] / 1000 + r["play_s"]
    if ok:
        labels = [r["q"] for r in ok]
        parts = {
            "判定說完（靜音 0.9 s）": [r["t_end_detect"] for r in ok],
            "上傳錄音": [r["upload_ms"] / 1000 for r in ok],
            "語音轉文字": [r["stt_s"] for r in ok],
            "產生第一句": [max(r["first_s"] - r["stt_s"], 0) for r in ok],
            "語音合成第一句": [max(r["play_s"] - r["first_s"], 0) for r in ok],
        }
        fig, ax = plt.subplots(figsize=(6.4, 0.34 * len(ok) + 1.3), dpi=200)
        left = np.zeros(len(ok)); cols = [BLUE, ORANGE, AQUA, YELLOW, MAG]
        for (k, v), c in zip(parts.items(), cols):
            ax.barh(labels, v, left=left, color=c, edgecolor="white", linewidth=1, height=0.6, label=k)
            left += np.array(v)
        for y, r in enumerate(ok):
            ax.text(r["total"] + 0.08, y, f"{r['total']:.1f} s", va="center", fontsize=8, color="#191919")
        ax.invert_yaxis(); ax.set_xlabel("問題念完 → 筆電開始送出回答語音（秒）")
        ax.axvline(5, color="#999999", lw=1, ls="--")
        ax.xaxis.grid(True, color="#e5e5e5"); ax.set_axisbelow(True)
        ax.legend(ncol=3, fontsize=7.5, frameon=False, loc="upper center", bbox_to_anchor=(0.42, -0.2 - 0.5 / len(ok)))
        ax.set_xlim(0, max(r["total"] for r in ok) + 1.0)
        fig.tight_layout(); fig.savefig(os.path.join(OUT, "latency.png")); plt.close(fig)
        S["e4_parts"] = {k: st.mean(v) for k, v in parts.items()}
        S["e4_total"] = st.mean(r["total"] for r in ok)
        S["e4_ok"] = ok

for n in ["e5_skills", "e7_interrupt", "e8_offline", "e9_perf"]:
    d = J(n + ".json")
    if d is not None:
        S[n] = d

# 嘴型：音量與嘴型的相關、延遲
e9 = J("e9_perf.json")
if e9 and e9.get("lips"):
    res = []
    for tr in e9["lips"]:
        a = np.array(tr)
        if len(a) < 20:
            continue
        t, lv, mo = a[:, 0], a[:, 1], a[:, 2]
        tg = np.arange(t[0], t[-1], 10.0)
        L = np.interp(tg, t, lv); M = np.interp(tg, t, mo)
        best = max(range(0, 30), key=lambda k: np.corrcoef(L[:len(L) - k], M[k:])[0, 1])
        res.append({"r0": float(np.corrcoef(L, M)[0, 1]), "lag_ms": best * 10,
                    "r_lag": float(np.corrcoef(L[:len(L) - best], M[best:])[0, 1]), "n": len(a)})
        fig, ax = plt.subplots(figsize=(6.2, 2.5), dpi=200)
        tt = (t - t[0]) / 1000
        lvn = np.clip((lv - 0.02) / 0.25, 0, 1)
        ax.plot(tt, lvn, color="#9dc8f7", lw=1.2, label="播放音量（正規化）")
        ax.plot(tt, mo, color=ORANGE, lw=1.6, label="嘴巴張開程度")
        ax.set_xlabel("時間（秒）"); ax.set_ylim(0, 1.05); ax.legend(fontsize=8, frameon=False, ncol=2, loc="lower center", bbox_to_anchor=(0.5, 1.0))
        ax.yaxis.grid(True, color="#eeeeee"); ax.set_axisbelow(True)
        fig.tight_layout(); fig.savefig(os.path.join(OUT, "lip.png")); plt.close(fig)
    S["lip"] = res

json.dump(S, open(os.path.join(HERE, "data", "summary.json"), "w"), ensure_ascii=False, indent=1, default=float)
print(json.dumps({k: (v if k in ("e1", "e3", "e4_parts", "e4_total", "lip") else "…") for k, v in S.items()},
                 ensure_ascii=False, indent=1, default=float))
