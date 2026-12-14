"""E1 喚醒詞成功率 + 喚醒延遲；E2 誤喚醒（一般說話與相似詞）"""
import time, random, sys
import h

VOICES = ["zh-TW-HsiaoChenNeural", "zh-TW-HsiaoYuNeural", "zh-TW-YunJheNeural", "zh-CN-YunxiNeural"]
DIST = [("50 cm", 0.0), ("1 m", -6.0), ("2 m", -12.0), ("3 m", -15.6)]
REPS = 5

b = h.Board(); time.sleep(0.5)
PHR = {"A 連續快念": ("咪奇咪奇", "+0%"), "B 自然停頓": ("咪奇，咪奇", "-15%")}
clips = {(p, v): h.tts(PHR[p][0], v, PHR[p][1]) for p in PHR for v in VOICES}
trials = []
order = [("50 cm", 0.0, p, v, r) for p in PHR for v in VOICES for r in range(REPS)]
order += [(d, g, "B 自然停頓", v, r) for d, g in DIST[1:] for v in VOICES for r in range(REPS)]
random.seed(1); random.shuffle(order)
for n, (d, g, p, v, r) in enumerate(order):
    i = b.mark()
    t0, t1 = h.play(clips[(p, v)], g)
    res = b.wait(r"SR: 喚醒", i, 2.5)
    ok = res is not None
    lat = round(res[0] - t1, 3) if ok else None
    prob = float(res[1].split("prob=")[1]) if ok else None
    trials.append({"dist": d, "gain": g, "phrase": p, "voice": v, "ok": ok, "lat": lat, "prob": prob})
    print(n, d, p, v, ok, lat, prob, flush=True)
    if ok:
        time.sleep(0.8); b.key("x")          # S2 逾時 → 回待機
        b.wait(r"S2_LISTEN -> S1_IDLE", i, 2.0)
    time.sleep(1.2)
h.save_json("e1_wake.json", trials)

# E2：誤喚醒——一般說話（不含喚醒詞）連續播放，算有沒有被喚醒
SENT = ["今天的天氣真的很好，我們等一下去公園散步吧。", "這份報告明天早上就要交了，我還有兩章沒寫完。",
        "你晚餐想吃什麼？我覺得附近那家拉麵還不錯。", "期末考的範圍是第三章到第七章，記得複習。",
        "等一下記得把衣服收進來，好像快要下雨了。", "我剛剛看到一隻貓坐在窗台上曬太陽。",
        "這個程式一直出現記憶體不足的錯誤，好煩喔。", "週末要不要一起去看電影？聽說新片很好看。",
        "老師說下禮拜的實驗課改到星期四下午。", "我把鑰匙放在桌上了，你出門的時候記得帶。",
        "米奇米奇", "咪咪咪咪", "奇奇怪怪", "你的米其林指南在哪裡", "迷你迷你", "一起一起",
        "現在幾點了？我好像忘記看時間。", "這首歌的旋律好熟悉，好像在哪裡聽過。",
        "機器人可以幫我計時嗎？", "我們的專題叫做語音陪伴桌面機器人。"]
fw = []
i0 = b.mark()
t_start = time.monotonic(); total = 0.0
for rep in range(2):
    for k, s in enumerate(SENT):
        v = VOICES[(k + rep) % len(VOICES)]
        i = b.mark()
        t0, t1 = h.play(h.tts(s, v, "-15%"), 0.0)
        total += t1 - t0
        res = b.wait(r"SR: 喚醒", i, 1.2)
        if res:
            fw.append({"text": s, "voice": v})
            print("FALSE WAKE:", s, v, flush=True)
            time.sleep(0.8); b.key("x"); time.sleep(1.5)
h.save_json("e2_falsewake.json", {"played_s": total, "n_sent": 2 * len(SENT), "false": fw})
print("E2 played", round(total, 1), "s, false wakes", len(fw))
b.close()
