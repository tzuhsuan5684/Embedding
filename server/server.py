"""RobotFace 筆電端伺服器（F3 開放式問答）

ESP32 上傳一段話 → 語音轉文字（faster-whisper）→ 小語言模型（Ollama Qwen）→ 文字轉語音（edge-tts）→ 串流回 ESP32。
保留最近 5 輪對話當記憶（每條連線各自一份）；使用者的名字和喜好另外存在 memory.json（重開也記得）。
計時、報時、天氣、記名字見 skills.py；起床早安、課表、吃藥提醒見 schedule.py（設定網頁 webui.py）。

流水線（降低「講完 → 開口」的延遲）：
  * LLM 用串流輸出，一邊生成一邊切句子；第一句一出來就送去 TTS，不等整段生成完
  * 每句 TTS 同時開始合成，依序送出；第一句的語音好了就先播
  * 啟動時先暖機 Whisper 與 Ollama，Ollama 模型常駐記憶體（不會閒置 5 分鐘就卸載，下次又要重新載入）

協定（WebSocket，音訊皆為 16 kHz、16-bit、單聲道 PCM）：
  ESP32 → 筆電  {"type":"listen_start","id":N}  二進位音訊…  {"type":"listen_end","id":N}  {"type":"cancel","id":N}
                {"type":"text","text":"現在幾點","id":N}   直接送文字（本機指令「現在幾點」請筆電念時間）
                {"type":"announce_ok","id":A}              板子有空，可以開始主動提醒
  筆電 → ESP32  {"type":"stt","text":"...","id":N}
                {"type":"timer","seconds":180,"id":N}   開始計時（0 = 取消），在 reply 之前送
                {"type":"announce","id":A}              有提醒要講（起床、課表、吃藥）；板子回 announce_ok 後
                                                        照一般回覆送 reply → TTS → tts_end（id = A）
                {"type":"reply","text":"...","emotion":"happy","id":N}
                二進位 TTS 音訊…  {"type":"tts_end","id":N}
                {"type":"error","message":"...","id":N}

用法：
  python server.py            正式模式（需要 requirements.txt 的套件 + Ollama + 網路給 edge-tts）
  python server.py --mock     測試模式：不跑模型，固定回覆 + 嗶聲，只需要 websockets、numpy
  python server.py --save-audio   另外把板子上傳的每段錄音存到 recordings/（除錯用，預設不存）
"""
import argparse
import asyncio
import csv
import glob
import json
import logging
import os
import re
import shutil
import socket
import time
import wave
from collections import deque
from datetime import datetime

import numpy as np
from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed

from schedule import Schedule
from skills import Skills
from webui import start_webui

# Whisper 模型是公開的：不要自動帶電腦上存的 Hugging Face 權杖（過期的權杖會讓下載失敗）
os.environ.setdefault("HF_HUB_DISABLE_IMPLICIT_TOKEN", "1")
os.environ.setdefault("HF_HUB_DISABLE_SYMLINKS_WARNING", "1")

RATE = 16000
EMOTIONS = ["neutral", "happy", "excited", "surprise", "confused", "shy", "angry", "caring"]
MEMORY_TURNS = 5
SEND_CHUNK = 3200                 # 每幀 0.1 秒（3200 bytes）
MAX_LEAD = 1.5                    # 最多領先播放進度幾秒（ESP32 喇叭緩衝約 2 秒，不會塞爆）
SENTENCE_END = "。！？!?；;…\n"
FIRST_SPLIT = "，,、"              # 第一句遇到逗號就先切，讓第一段語音早點出來
FIRST_MIN_CHARS = 6

PERSONA_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "persona.md")
DEFAULT_PERSONA = "你是一台放在桌上的可愛語音機器人。"

# 輸出格式固定寫在程式裡（角色設定檔改壞了也不會讓 ESP32 收到看不懂的格式）
FORMAT_RULES = (
    "回答規則：\n"
    "- 用繁體中文、口語，一到兩句、40 字以內；不要夾雜英文，不要用表情符號、條列或 Markdown。\n"
    "- 不要照抄或重複使用者的話，要真的回應：回答問題、接話、說出感受，或反問對方。\n"
    "- 使用者的話是語音辨識的結果，可能有錯字或缺字；請猜最可能的意思來回答，真的聽不懂就請對方再說一次。\n"
    "- 只寫要念出來的話：不要用括號寫動作、旁白或語氣（例如「（悄悄說）」「(笑)」），括號裡的字不會被念出來。\n"
    "- 不要編造你不知道的事：你看不到、摸不到，也不知道使用者今天做了什麼、天氣或新聞；不知道就說不知道，或反問對方。\n"
    "- 只輸出 JSON：{\"emotion\": \"情緒\", \"text\": \"回答內容\"}（emotion 一定要寫在前面），"
    f"情緒只能是 {', '.join(EMOTIONS)} 其中之一，依照回答的語氣選；"
    "對方難過、累、不舒服時用 caring（溫柔關心），被誇獎時用 shy。"
)

# Whisper 提示：偏向輸出繁體字，並偏向常見問句裡的詞（短句最容易聽錯，例如「幾點」被聽成「擠點」）
STT_PROMPT = "以下是繁體中文的對話。現在幾點？今天星期幾？今天幾月幾號？你叫什麼名字？講個笑話。"

# TTS 發音修正：edge-tts 念錯的破音字，送去合成前換成同音字（只影響念法，顯示的文字不變）
PRONOUNCE = {"行程": "形程", "行事曆": "形事曆"}

# TTS 響度：edge-tts 原始語音約 -20 dBFS，比提示音小 15 dB；拉到目標響度後再柔性限幅，避免破音
TTS_TARGET_DBFS = -14.0
TTS_PEAK = 0.89                   # 限幅上限（約 -1 dBFS）

log = logging.getLogger("robot")

RECORD_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "recordings")
RECORD_MIN_FREE_MB = 1024         # 硬碟剩不到 1 GB 就不存錄音


class Recorder:
    """--save-audio：把每段上傳的錄音存成 wav，並在 index.csv 記下聽到什麼、回了什麼（除錯用）

    硬碟保護：資料夾總大小超過 max_mb 就從最舊的刪起；硬碟剩不到 1 GB 時暫停存檔。
    一秒錄音約 32 KB，預設上限 200 MB 約可存 6000 句（3 秒一句）。
    """

    def __init__(self, folder: str, max_mb: float):
        self.folder, self.max_bytes = folder, int(max_mb * 1024 * 1024)
        os.makedirs(folder, exist_ok=True)
        self.index = os.path.join(folder, "index.csv")
        if not os.path.exists(self.index):          # utf-8-sig：Windows Excel 打開中文才不會亂碼
            with open(self.index, "w", newline="", encoding="utf-8-sig") as f:
                csv.writer(f).writerow(["時間", "檔名", "秒數", "音量dBFS", "聽到", "回覆"])
        self.low_disk_warned = False
        log.info("錄音存到 %s（上限 %.0f MB，超過就刪最舊的）", folder, max_mb)

    def save(self, turn, pcm: np.ndarray, heard: str, reply: str):
        if shutil.disk_usage(self.folder).free < RECORD_MIN_FREE_MB * 1024 * 1024:
            if not self.low_disk_warned:
                log.warning("硬碟剩不到 %d MB，暫停存錄音", RECORD_MIN_FREE_MB)
                self.low_disk_warned = True
            return
        self.low_disk_warned = False
        now = datetime.now()
        name = f"{now:%Y%m%d-%H%M%S}_{turn}.wav"
        with wave.open(os.path.join(self.folder, name), "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(RATE)
            w.writeframes(pcm.tobytes())
        with open(self.index, "a", newline="", encoding="utf-8-sig") as f:
            csv.writer(f).writerow([f"{now:%Y-%m-%d %H:%M:%S}", name, f"{len(pcm) / RATE:.1f}",
                                    f"{dbfs(pcm):.1f}", heard, reply])
        self.prune()

    def prune(self):
        files = sorted(glob.glob(os.path.join(self.folder, "*.wav")))     # 檔名開頭是時間 → 排序 = 由舊到新
        sizes = {f: os.path.getsize(f) for f in files}
        total = sum(sizes.values())
        for f in files:
            if total <= self.max_bytes:
                break
            total -= sizes[f]
            os.remove(f)


def dbfs(pcm: np.ndarray) -> float:
    """int16 音訊的 RMS 音量（dBFS，0 = 最大聲；說話通常在 -35 ~ -15）"""
    rms = float(np.sqrt(np.mean(pcm.astype(np.float32) ** 2))) if len(pcm) else 0.0
    return 20 * np.log10(max(rms, 1.0) / 32768)


_PARENS = re.compile(r"（[^（）]*）|\([^()]*\)|【[^【】]*】|\[[^\[\]]*\]|\*[^*]*\*")
_OPEN = re.compile(r"[（(【\[*][^）)】\]*]*$")


def strip_asides(text: str, final: bool = False) -> str:
    """刪掉括號裡的動作 / 旁白，例如「（悄悄說）」「(笑)」；還沒收完的括號先截掉，等關上再決定"""
    text = _PARENS.sub("", text)
    if not final:
        text = _OPEN.sub("", text)
    return text


def load_persona(path: str) -> tuple[str, list[dict]]:
    """讀角色設定檔 → (角色描述, 示範對話 messages)。格式見 persona.md 開頭的說明。"""
    try:
        with open(path, encoding="utf-8-sig") as f:      # -sig：Windows 記事本存檔會加 BOM
            lines = [ln.rstrip() for ln in f if not ln.lstrip().startswith("#") or ln.startswith("## ")]
    except FileNotFoundError:
        log.warning("找不到角色設定檔 %s，用預設角色", path)
        return DEFAULT_PERSONA, []
    persona, shots, in_examples, user = [], [], False, None
    for ln in lines:
        if ln.startswith("## "):
            in_examples = "範例" in ln
            continue
        if not in_examples:
            persona.append(ln)
            continue
        if "：" not in ln:
            continue
        who, said = (s.strip() for s in ln.split("：", 1))
        if who == "使用者":
            user = said
        elif user is not None and "｜" in said:
            emotion, text = (s.strip() for s in said.split("｜", 1))
            if emotion not in EMOTIONS:
                log.warning("角色設定檔的情緒 %r 不在清單內，改成 neutral", emotion)
                emotion = "neutral"
            shots.append({"role": "user", "content": user})
            shots.append({"role": "assistant",
                          "content": json.dumps({"emotion": emotion, "text": text}, ensure_ascii=False)})
            user = None
    return "\n".join(persona).strip() or DEFAULT_PERSONA, shots


def now_text() -> str:
    """現在時間（筆電本機時間），例如「2026 年 12 月 7 日 星期一 下午 3:05」；每次問答都重算"""
    t = datetime.now()
    hour = t.hour % 12 or 12
    part = "凌晨" if t.hour < 6 else "上午" if t.hour < 12 else "中午" if t.hour < 13 else "下午" if t.hour < 18 else "晚上"
    return f"{t.year} 年 {t.month} 月 {t.day} 日 星期{'一二三四五六日'[t.weekday()]} {part} {hour}:{t.minute:02d}"


def normalize_loudness(pcm: np.ndarray) -> np.ndarray:
    """int16 語音 → 拉到 TTS_TARGET_DBFS，超過 TTS_PEAK 的部分用 tanh 柔性壓縮"""
    x = pcm.astype(np.float32) / 32768.0
    rms = float(np.sqrt(np.mean(x ** 2))) if len(x) else 0.0
    if rms < 1e-4:                                   # 幾乎無聲：不放大雜訊
        return pcm
    x *= 10 ** (TTS_TARGET_DBFS / 20) / rms
    over = np.abs(x) > TTS_PEAK * 0.7                # 只壓接近上限的峰值，其餘保持線性
    knee = TTS_PEAK * 0.7
    x[over] = np.sign(x[over]) * (knee + (TTS_PEAK - knee) * np.tanh((np.abs(x[over]) - knee) / (TTS_PEAK - knee)))
    return (x * 32767).astype(np.int16)


# ───────── 語音轉文字 ─────────
class STT:
    def __init__(self, model_name: str):
        from faster_whisper import WhisperModel
        log.info("載入 Whisper 模型 %s …", model_name)
        self.model = WhisperModel(model_name, device="cpu", compute_type="int8")

    def __call__(self, pcm: np.ndarray) -> str:
        audio = pcm.astype(np.float32) / 32768.0
        segments, _ = self.model.transcribe(
            audio, language="zh", beam_size=1, vad_filter=True,
            initial_prompt=STT_PROMPT)
        return "".join(s.text for s in segments).strip()

    def warmup(self):
        noise = (np.random.default_rng(0).standard_normal(RATE) * 0.01).astype(np.float32)
        for _ in self.model.transcribe(noise, language="zh", beam_size=1)[0]:
            pass


# ───────── 語言模型 ─────────
class LLM:
    def __init__(self, model_name: str, persona_file: str = PERSONA_FILE):
        import ollama
        self.client = ollama.AsyncClient()
        self.model = model_name
        persona, self.shots = load_persona(persona_file)
        self.system = f"{persona}\n\n{FORMAT_RULES}"
        # qwen3 等「會思考」的模型：關掉思考，不然要先想好幾秒才開口
        self.extra = {"think": False} if model_name.startswith(("qwen3", "deepseek-r1")) else {}
        log.info("語言模型 %s，角色設定 %s（%d 組範例）", model_name, persona_file, len(self.shots) // 2)

    async def stream(self, text: str, history: deque, context: list[str] = ()):
        """逐段產生模型輸出的原始文字（JSON 片段）；context = skills.py 補充的資料（天氣、名字…）"""
        system = f"{self.system}\n\n現在時間：{now_text()}。被問到日期、星期或時間時照這個回答，沒被問到就不用提。"
        if context:
            system += "\n" + "\n".join(context)
        messages = [{"role": "system", "content": system}, *self.shots, *history,
                    {"role": "user", "content": text}]
        async for part in await self.client.chat(
                model=self.model, messages=messages, format="json", stream=True, keep_alive=-1,
                options={"temperature": 0.7, "num_predict": 120}, **self.extra):
            yield part["message"]["content"]

    async def warmup(self):
        await self.client.chat(model=self.model, messages=[{"role": "user", "content": "hi"}],
                               keep_alive=-1, options={"num_predict": 1}, **self.extra)


class ReplyParser:
    """一邊收 LLM 的 JSON 片段 {"emotion": "...", "text": "..."}，一邊取出 emotion 與已生成的 text"""
    _EMO = re.compile(r'"emotion"\s*:\s*"([^"]*)"')
    _TEXT = re.compile(r'"text"\s*:\s*"')

    def __init__(self):
        self.raw = ""
        self.emotion: str | None = None
        self.text = ""
        self.text_done = False
        self._start: int | None = None

    def feed(self, chunk: str):
        self.raw += chunk
        if self.emotion is None and (m := self._EMO.search(self.raw)):
            self.emotion = m.group(1).strip().lower()
        if self._start is None and (m := self._TEXT.search(self.raw)):
            self._start = m.end()
        if self._start is not None and not self.text_done:
            self.text, self.text_done = _json_string_prefix(self.raw, self._start)

    def finish(self) -> tuple[str, str]:
        """生成結束：回傳最終 (text, emotion)；格式不對時退回整段解析"""
        if self._start is None:
            return parse_reply(self.raw)
        emotion = self.emotion if self.emotion in EMOTIONS else "neutral"
        return self.text.strip() or "嗯…我不知道怎麼回答。", emotion


_ESC = {'"': '"', "\\": "\\", "/": "/", "b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t"}


def _json_string_prefix(raw: str, i: int) -> tuple[str, bool]:
    """從 raw[i] 開始解 JSON 字串內容（可能還沒收完）；回傳 (目前解出的文字, 是否已遇到結尾引號)"""
    out = []
    while i < len(raw):
        c = raw[i]
        if c == '"':
            return "".join(out), True
        if c == "\\":
            if i + 1 >= len(raw):
                break
            e = raw[i + 1]
            if e == "u":
                if i + 6 > len(raw):
                    break
                try:
                    out.append(chr(int(raw[i + 2:i + 6], 16)))
                except ValueError:
                    pass
                i += 6
                continue
            out.append(_ESC.get(e, e))
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out), False


class SentenceSplitter:
    """把逐漸變長的回答切成句子：遇到句尾標點就切；第一句夠長時遇到逗號也先切"""

    def __init__(self):
        self.pos = 0
        self.count = 0

    def take(self, text: str, final: bool = False) -> list[str]:
        out = []
        i = self.pos
        while i < len(text):
            c = text[i]
            seg_len = i + 1 - self.pos
            if c in SENTENCE_END or (self.count == 0 and c in FIRST_SPLIT and seg_len >= FIRST_MIN_CHARS):
                self._emit(text[self.pos:i + 1], out)
                self.pos = i + 1
            i += 1
        if final and self.pos < len(text):
            self._emit(text[self.pos:], out)
            self.pos = len(text)
        return out

    def _emit(self, seg: str, out: list):
        seg = seg.strip()
        if any(ch.isalnum() for ch in seg):      # 只有標點的片段不用念
            out.append(seg)
            self.count += 1


def parse_reply(raw: str) -> tuple[str, str]:
    """模型輸出 → (text, emotion)；格式不對就整段當回答、情緒 neutral"""
    try:
        data = json.loads(raw)
        text = str(data.get("text", "")).strip()
        emotion = str(data.get("emotion", "neutral")).strip().lower()
    except (json.JSONDecodeError, AttributeError):
        text, emotion = raw.strip(), "neutral"
    if emotion not in EMOTIONS:
        emotion = "neutral"
    return text or "嗯…我不知道怎麼回答。", emotion


# ───────── 文字轉語音 ─────────
class TTS:
    def __init__(self, voice: str):
        import edge_tts      # noqa: F401  先確認有裝
        import miniaudio     # noqa: F401
        self.voice = voice

    async def __call__(self, text: str) -> bytes:
        import edge_tts
        import miniaudio
        for wrong, right in PRONOUNCE.items():
            text = text.replace(wrong, right)
        mp3 = bytearray()
        async for chunk in edge_tts.Communicate(text, self.voice).stream():
            if chunk["type"] == "audio":
                mp3 += chunk["data"]
        decoded = miniaudio.decode(bytes(mp3), output_format=miniaudio.SampleFormat.SIGNED16,
                                   nchannels=1, sample_rate=RATE)
        return normalize_loudness(np.frombuffer(decoded.samples, dtype=np.int16)).tobytes()


# ───────── 測試模式 ─────────
class Mock:
    def __init__(self):
        self.n = 0

    def stt(self, pcm: np.ndarray) -> str:
        return f"（測試）收到 {len(pcm) / RATE:.1f} 秒的聲音"

    async def llm_stream(self, text: str, history: deque, context: list[str] = ()):
        self.n += 1
        raw = json.dumps({"emotion": EMOTIONS[self.n % len(EMOTIONS)],
                          "text": f"這是第 {self.n} 次測試回覆，一切正常。"}, ensure_ascii=False)
        for i in range(0, len(raw), 4):                 # 模擬一段一段吐出來
            await asyncio.sleep(0.02)
            yield raw[i:i + 4]

    async def tts(self, text: str) -> bytes:
        t = np.arange(int(RATE * 0.25)) / RATE
        tone = lambda hz: (np.sin(2 * np.pi * hz * t) * 8000).astype(np.int16)
        gap = np.zeros(int(RATE * 0.1), np.int16)
        return np.concatenate([tone(660), gap, tone(880), gap, tone(1100)]).tobytes()


# ───────── 連線處理 ─────────
class Session:
    def __init__(self, ws, engine):
        self.ws = ws
        self.engine = engine
        self.history: deque = deque(maxlen=MEMORY_TURNS * 2)
        self.audio = bytearray()
        self.turn = None          # 正在收音的編號
        self.task: asyncio.Task | None = None
        self.task_turn = None

    async def send(self, **msg):
        await self.ws.send(json.dumps(msg, ensure_ascii=False))

    def cancel(self):
        if self.task and not self.task.done():
            self.task.cancel()

    async def run(self):
        async for msg in self.ws:
            if isinstance(msg, bytes):
                if self.turn is not None:
                    self.audio += msg
                continue
            try:
                m = json.loads(msg)
            except json.JSONDecodeError:
                continue
            t, turn = m.get("type"), m.get("id")
            if t == "listen_start":
                self.cancel()
                self.turn, self.audio = turn, bytearray()
            elif t == "listen_end" and turn == self.turn:
                audio, self.turn = bytes(self.audio), None
                self.task_turn = turn
                self.task = asyncio.create_task(self.answer(turn, audio))
            elif t == "text":                                # 不用語音辨識，直接給文字
                self.cancel()
                self.task_turn = turn
                self.task = asyncio.create_task(self.answer(turn, None, str(m.get("text", ""))))
            elif t == "announce_ok":                         # 板子有空了：交給 Engine.announce 繼續
                fut = self.engine.waiting.get(turn)
                if fut and not fut.done():
                    fut.set_result(self)
            elif t == "cancel" and turn == self.task_turn:
                self.cancel()

    async def answer(self, turn, audio: bytes | None, given_text: str = ""):
        e = self.engine
        t0 = time.perf_counter()
        tts_q: asyncio.Queue = asyncio.Queue()           # 依序放每句的 TTS 任務；None = 結束
        pcm, heard, reply = None, None, ""
        sender = None
        pending: list[asyncio.Task] = []
        try:
            if audio is None:
                text = given_text
                log.info("[%s] 收到文字：%s", turn, text)
            else:
                pcm = np.frombuffer(audio, dtype=np.int16)
                log.info("[%s] 收到 %.1f 秒音訊，音量 %.1f dBFS", turn, len(pcm) / RATE, dbfs(pcm))
                text = await asyncio.to_thread(e.stt, pcm)
                heard = text
                log.info("[%s] 聽到：%s（%.1f s）", turn, text, time.perf_counter() - t0)
            await self.send(type="stt", text=text, id=turn)
            if not text:
                return

            skill = await asyncio.to_thread(e.skills.handle, text)
            if skill.send:
                await self.send(**skill.send, id=turn)
            if skill.reply:                              # 計時、報時、查行程：固定句子，不問語言模型
                reply, emotion = skill.reply, skill.emotion
                log.info("[%s] 回覆 [%s]：%s（%.1f s，固定回答）", turn, emotion, reply, time.perf_counter() - t0)
                await self.speak_fixed(turn, reply, emotion, t0)
                self.history.append({"role": "user", "content": text})
                self.history.append({"role": "assistant", "content": json.dumps(
                    {"emotion": emotion, "text": reply}, ensure_ascii=False)})
                return

            parser, splitter = ReplyParser(), SentenceSplitter()
            ready: list[str] = []                        # 已切好、等 emotion 確定後才送 TTS 的句子
            replied = False

            async def flush(final=False):
                nonlocal replied, sender
                spoken = strip_asides(parser.text, final or parser.text_done)
                ready.extend(splitter.take(spoken, final or parser.text_done))
                if not ready or (parser.emotion is None and not final):
                    return                               # 先知道情緒才送 reply（ESP32 收到 reply 才收語音）
                if not replied:
                    replied = True
                    emo = parser.emotion if parser.emotion in EMOTIONS else "neutral"
                    await self.send(type="reply", text=spoken, emotion=emo, id=turn)
                    log.info("[%s] 第一句 [%s]：%s（%.1f s）", turn, emo, ready[0], time.perf_counter() - t0)
                    sender = asyncio.create_task(self._send_audio(turn, tts_q, t0))
                for seg in ready:
                    task = asyncio.create_task(e.tts(seg))   # 每句同時開始合成
                    pending.append(task)
                    await tts_q.put(task)
                ready.clear()

            async for chunk in e.llm_stream(text, self.history, skill.context):
                parser.feed(chunk)
                await flush()
            reply, emotion = parser.finish()
            if (cleaned := strip_asides(reply, True).strip()):
                reply = cleaned
            if parser.emotion is None or parser.emotion not in EMOTIONS:
                parser.emotion = emotion
            if not parser.text:                          # 模型沒照格式：整段當一句
                parser.text, parser.text_done = reply, True
            await flush(final=True)
            log.info("[%s] 回覆 [%s]：%s（%.1f s）", turn, emotion, reply, time.perf_counter() - t0)

            await tts_q.put(None)
            if sender:
                await sender
            await self.send(type="tts_end", id=turn)

            self.history.append({"role": "user", "content": text})
            self.history.append({"role": "assistant", "content": json.dumps(
                {"emotion": emotion, "text": reply}, ensure_ascii=False)})
        except asyncio.CancelledError:
            log.info("[%s] 已取消", turn)
            raise
        except ConnectionClosed:
            pass
        except Exception as ex:                       # 模型或網路出錯：告訴 ESP32，讓它顯示困惑
            log.exception("[%s] 處理失敗", turn)
            try:
                await self.send(type="error", message=str(ex)[:120], id=turn)
            except ConnectionClosed:
                pass
        finally:
            if e.recorder and pcm is not None and heard is not None:
                try:
                    e.recorder.save(turn, pcm, heard, reply)
                except OSError as ex:
                    log.warning("[%s] 錄音存檔失敗：%s", turn, ex)
            for task in pending:
                task.cancel()
            if sender and not sender.done():
                sender.cancel()

    async def speak_fixed(self, turn, text: str, emotion: str, t0: float, tts_task: asyncio.Task | None = None):
        """念一句固定的話：reply → TTS 語音 → tts_end（tts_task = 已經在合成的語音，可省略）"""
        tts_q: asyncio.Queue = asyncio.Queue()
        task = tts_task or asyncio.create_task(self.engine.tts(text))
        await self.send(type="reply", text=text, emotion=emotion, id=turn)
        sender = asyncio.create_task(self._send_audio(turn, tts_q, t0))
        try:
            await tts_q.put(task)
            await tts_q.put(None)
            await sender
            await self.send(type="tts_end", id=turn)
        finally:
            if not sender.done():
                sender.cancel()

    async def speak_announce(self, aid: int, text: str, emotion: str, tts_task: asyncio.Task):
        """主動提醒：當成這條連線的一輪問答來念（板子點螢幕取消時會送 cancel，可以中斷）"""
        self.cancel()
        self.task_turn = aid
        self.task = asyncio.create_task(self.speak_fixed(aid, text, emotion, time.perf_counter(), tts_task))
        try:
            await self.task
        except asyncio.CancelledError:
            log.info("[%s] 提醒被打斷", aid)

    async def _send_audio(self, turn, tts_q: asyncio.Queue, t0: float):
        """依序取出每句的語音送給 ESP32；最多領先播放進度 MAX_LEAD 秒"""
        start, sent = None, 0.0                          # 開始送的時間、已送出的秒數
        while (task := await tts_q.get()) is not None:
            pcm = await task
            if start is None:
                start = time.perf_counter()
                log.info("[%s] 開始播放（%.1f s）", turn, start - t0)
            for i in range(0, len(pcm), SEND_CHUNK):
                lead = sent - (time.perf_counter() - start)
                if lead > MAX_LEAD:
                    await asyncio.sleep(lead - MAX_LEAD)
                chunk = pcm[i:i + SEND_CHUNK]
                await self.ws.send(chunk)
                sent = max(sent, time.perf_counter() - start) + len(chunk) / 2 / RATE


class Engine:
    def __init__(self, args):
        self.recorder = Recorder(args.save_audio, args.save_audio_mb) if args.save_audio else None
        self.skills = Skills(args.city, args.lat, args.lon)
        self.schedule = Schedule(self.skills)
        self.skills.schedule = self.schedule
        self.sessions: set[Session] = set()          # 目前連著的板子（和 test_client）
        self.waiting: dict[int, asyncio.Future] = {} # 主動提醒：等板子回 announce_ok
        self.announce_id = 1_000_000                 # 和板子自己的問答編號錯開
        self.bg: set[asyncio.Task] = set()           # 背景工作要留參照，才不會被回收
        if args.mock:
            m = Mock()
            self.stt, self.llm_stream, self.tts = m.stt, m.llm_stream, m.tts
            self.llm = None
        else:
            self.stt = STT(args.whisper)
            self.llm = LLM(args.model, args.persona)
            self.llm_stream = self.llm.stream
            self.tts = TTS(args.voice)

    def spawn(self, coro):
        task = asyncio.create_task(coro)
        self.bg.add(task)
        task.add_done_callback(self.bg.discard)
        return task

    def board_connected(self) -> bool:
        return any(s.ws.remote_address and s.ws.remote_address[0] not in ("127.0.0.1", "::1") for s in self.sessions)

    async def announce(self, text: str, emotion: str, tag: str = "提醒", expire: int = 600):
        """叫板子主動說話；板子在忙（對話中）就每 10 秒再問一次，最多等 expire 秒（預設 10 分鐘）"""
        self.announce_id += 1
        aid = self.announce_id
        log.info("[%s] %s [%s]：%s", aid, tag, emotion, text)
        tts_task = asyncio.create_task(self.tts(text))          # 先合成好，板子一有空馬上講
        deadline = time.monotonic() + expire
        try:
            while time.monotonic() < deadline:
                fut = asyncio.get_running_loop().create_future()
                self.waiting[aid] = fut
                for s in list(self.sessions):
                    try:
                        await s.send(type="announce", id=aid)
                    except ConnectionClosed:
                        pass
                try:
                    session = await asyncio.wait_for(fut, 10)
                except asyncio.TimeoutError:
                    continue
                await session.speak_announce(aid, text, emotion, tts_task)
                return
            log.warning("[%s] 板子一直沒空（或沒連線），放棄這則%s", aid, tag)
        finally:
            self.waiting.pop(aid, None)
            if not tts_task.done():
                tts_task.cancel()

    async def scheduler(self):
        """每 10 秒看一次作息表，時間到就主動提醒"""
        while True:
            try:
                for _key, text, emotion, expire in await asyncio.to_thread(self.schedule.due):
                    self.spawn(self.announce(text, emotion, expire=expire))
            except Exception:
                log.exception("作息檢查失敗")
            await asyncio.sleep(10)

    async def warmup(self):
        """第一次跑模型特別慢（載入、配置記憶體）：啟動時先跑一次，別讓第一個問題等"""
        if self.llm is None:
            return
        t0 = time.perf_counter()
        await asyncio.gather(asyncio.to_thread(self.stt.warmup), self.llm.warmup())
        log.info("模型暖機完成（%.1f s）", time.perf_counter() - t0)


def lan_ip() -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("10.255.255.255", 1))
            return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"


async def main():
    ap = argparse.ArgumentParser(description="RobotFace 筆電端伺服器")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--mock", action="store_true", help="測試模式：不跑模型")
    ap.add_argument("--whisper", default="small", help="faster-whisper 模型（tiny/base/small/medium）")
    ap.add_argument("--model", default="qwen3:4b", help="Ollama 模型名稱（電腦較慢可改 qwen2.5:1.5b）")
    ap.add_argument("--voice", default="zh-TW-HsiaoChenNeural", help="edge-tts 聲音")
    ap.add_argument("--persona", default=PERSONA_FILE, help="角色設定檔（預設 persona.md）")
    ap.add_argument("--city", default="中壢", help="天氣的地點名稱（念給使用者聽）")
    ap.add_argument("--lat", type=float, default=24.9653, help="天氣地點的緯度（預設中壢）")
    ap.add_argument("--lon", type=float, default=121.2246, help="天氣地點的經度（預設中壢）")
    ap.add_argument("--web-port", type=int, default=8080, help="作息設定網頁的埠（0 = 不開網頁）")
    ap.add_argument("--web-host", default="0.0.0.0",
                    help="預設同一個 WiFi 的手機都能開設定網頁；改成 127.0.0.1 就只有這台筆電能開")
    ap.add_argument("--save-audio", nargs="?", const=RECORD_DIR, metavar="資料夾",
                    help="存下板子上傳的每段錄音和辨識結果（預設 recordings/），除錯用")
    ap.add_argument("--save-audio-mb", type=float, default=200,
                    help="錄音資料夾上限（MB），超過就刪最舊的，預設 200")
    args = ap.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s", datefmt="%H:%M:%S")

    engine = Engine(args)
    await engine.warmup()
    if args.web_port:
        start_webui(args.web_host, args.web_port, engine, asyncio.get_running_loop(), lan_ip())
    engine.spawn(engine.scheduler())

    async def handler(ws):
        log.info("ESP32 連線：%s", ws.remote_address)
        session = Session(ws, engine)
        engine.sessions.add(session)
        try:
            await session.run()
        except ConnectionClosed:
            pass
        finally:
            engine.sessions.discard(session)
        log.info("ESP32 斷線：%s", ws.remote_address)

    async with serve(handler, "0.0.0.0", args.port, max_size=2 ** 20, ping_interval=10, ping_timeout=10):
        log.info("伺服器啟動%s。wifi_config.h 填：", "（測試模式）" if args.mock else "")
        log.info('  #define SERVER_URL "ws://%s:%d"', lan_ip(), args.port)
        await asyncio.Future()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
