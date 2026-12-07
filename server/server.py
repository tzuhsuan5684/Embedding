"""RobotFace 筆電端伺服器（F3 開放式問答）

ESP32 上傳一段話 → 語音轉文字（faster-whisper）→ 小語言模型（Ollama Qwen）→ 文字轉語音（edge-tts）→ 串流回 ESP32。
保留最近 5 輪對話當記憶（每條連線各自一份）。

流水線（降低「講完 → 開口」的延遲）：
  * LLM 用串流輸出，一邊生成一邊切句子；第一句一出來就送去 TTS，不等整段生成完
  * 每句 TTS 同時開始合成，依序送出；第一句的語音好了就先播
  * 啟動時先暖機 Whisper 與 Ollama，Ollama 模型常駐記憶體（不會閒置 5 分鐘就卸載，下次又要重新載入）

協定（WebSocket，音訊皆為 16 kHz、16-bit、單聲道 PCM）：
  ESP32 → 筆電  {"type":"listen_start","id":N}  二進位音訊…  {"type":"listen_end","id":N}  {"type":"cancel","id":N}
  筆電 → ESP32  {"type":"stt","text":"...","id":N}
                {"type":"reply","text":"...","emotion":"happy","id":N}
                二進位 TTS 音訊…  {"type":"tts_end","id":N}
                {"type":"error","message":"...","id":N}

用法：
  python server.py            正式模式（需要 requirements.txt 的套件 + Ollama + 網路給 edge-tts）
  python server.py --mock     測試模式：不跑模型，固定回覆 + 嗶聲，只需要 websockets、numpy
"""
import argparse
import asyncio
import json
import logging
import os
import re
import socket
import time
from collections import deque

import numpy as np
from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed

# Whisper 模型是公開的：不要自動帶電腦上存的 Hugging Face 權杖（過期的權杖會讓下載失敗）
os.environ.setdefault("HF_HUB_DISABLE_IMPLICIT_TOKEN", "1")
os.environ.setdefault("HF_HUB_DISABLE_SYMLINKS_WARNING", "1")

RATE = 16000
EMOTIONS = ["neutral", "happy", "excited", "surprise", "confused", "shy", "angry"]
MEMORY_TURNS = 5
SEND_CHUNK = 3200                 # 每幀 0.1 秒（3200 bytes）
MAX_LEAD = 1.5                    # 最多領先播放進度幾秒（ESP32 喇叭緩衝約 2 秒，不會塞爆）
SENTENCE_END = "。！？!?；;…\n"
FIRST_SPLIT = "，,、"              # 第一句遇到逗號就先切，讓第一段語音早點出來
FIRST_MIN_CHARS = 6

SYSTEM_PROMPT = (
    "你是一台放在桌上的可愛語音機器人，用繁體中文、口語、簡短地回答（一到兩句、40 字以內），"
    "不要用表情符號、條列或 Markdown。"
    "只輸出 JSON：{\"emotion\": \"情緒\", \"text\": \"回答內容\"}（emotion 一定要寫在前面），"
    f"情緒只能是 {', '.join(EMOTIONS)} 其中之一，依照回答的語氣選。"
)

log = logging.getLogger("robot")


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
            initial_prompt="以下是繁體中文的句子。")          # 讓 Whisper 偏向輸出繁體字
        return "".join(s.text for s in segments).strip()

    def warmup(self):
        noise = (np.random.default_rng(0).standard_normal(RATE) * 0.01).astype(np.float32)
        for _ in self.model.transcribe(noise, language="zh", beam_size=1)[0]:
            pass


# ───────── 語言模型 ─────────
class LLM:
    def __init__(self, model_name: str):
        import ollama
        self.client = ollama.AsyncClient()
        self.model = model_name

    async def stream(self, text: str, history: deque):
        """逐段產生模型輸出的原始文字（JSON 片段）"""
        messages = [{"role": "system", "content": SYSTEM_PROMPT}, *history, {"role": "user", "content": text}]
        async for part in await self.client.chat(
                model=self.model, messages=messages, format="json", stream=True, keep_alive=-1,
                options={"temperature": 0.7, "num_predict": 120}):
            yield part["message"]["content"]

    async def warmup(self):
        await self.client.chat(model=self.model, messages=[{"role": "user", "content": "hi"}],
                               keep_alive=-1, options={"num_predict": 1})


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
        mp3 = bytearray()
        async for chunk in edge_tts.Communicate(text, self.voice).stream():
            if chunk["type"] == "audio":
                mp3 += chunk["data"]
        decoded = miniaudio.decode(bytes(mp3), output_format=miniaudio.SampleFormat.SIGNED16,
                                   nchannels=1, sample_rate=RATE)
        return decoded.samples.tobytes()


# ───────── 測試模式 ─────────
class Mock:
    def __init__(self):
        self.n = 0

    def stt(self, pcm: np.ndarray) -> str:
        return f"（測試）收到 {len(pcm) / RATE:.1f} 秒的聲音"

    async def llm_stream(self, text: str, history: deque):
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
            elif t == "cancel" and turn == self.task_turn:
                self.cancel()

    async def answer(self, turn, audio: bytes):
        e = self.engine
        t0 = time.perf_counter()
        tts_q: asyncio.Queue = asyncio.Queue()           # 依序放每句的 TTS 任務；None = 結束
        sender = None
        pending: list[asyncio.Task] = []
        try:
            pcm = np.frombuffer(audio, dtype=np.int16)
            log.info("[%s] 收到 %.1f 秒音訊", turn, len(pcm) / RATE)

            text = await asyncio.to_thread(e.stt, pcm)
            log.info("[%s] 聽到：%s（%.1f s）", turn, text, time.perf_counter() - t0)
            await self.send(type="stt", text=text, id=turn)
            if not text:
                return

            parser, splitter = ReplyParser(), SentenceSplitter()
            ready: list[str] = []                        # 已切好、等 emotion 確定後才送 TTS 的句子
            replied = False

            async def flush(final=False):
                nonlocal replied, sender
                ready.extend(splitter.take(parser.text, final or parser.text_done))
                if not ready or (parser.emotion is None and not final):
                    return                               # 先知道情緒才送 reply（ESP32 收到 reply 才收語音）
                if not replied:
                    replied = True
                    emo = parser.emotion if parser.emotion in EMOTIONS else "neutral"
                    await self.send(type="reply", text=parser.text, emotion=emo, id=turn)
                    log.info("[%s] 第一句 [%s]：%s（%.1f s）", turn, emo, ready[0], time.perf_counter() - t0)
                    sender = asyncio.create_task(self._send_audio(turn, tts_q, t0))
                for seg in ready:
                    task = asyncio.create_task(e.tts(seg))   # 每句同時開始合成
                    pending.append(task)
                    await tts_q.put(task)
                ready.clear()

            async for chunk in e.llm_stream(text, self.history):
                parser.feed(chunk)
                await flush()
            reply, emotion = parser.finish()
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
            for task in pending:
                task.cancel()
            if sender and not sender.done():
                sender.cancel()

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
        if args.mock:
            m = Mock()
            self.stt, self.llm_stream, self.tts = m.stt, m.llm_stream, m.tts
            self.llm = None
        else:
            self.stt = STT(args.whisper)
            self.llm = LLM(args.model)
            self.llm_stream = self.llm.stream
            self.tts = TTS(args.voice)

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
    ap.add_argument("--model", default="qwen2.5:1.5b", help="Ollama 模型名稱")
    ap.add_argument("--voice", default="zh-TW-HsiaoChenNeural", help="edge-tts 聲音")
    args = ap.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s", datefmt="%H:%M:%S")

    engine = Engine(args)
    await engine.warmup()

    async def handler(ws):
        log.info("ESP32 連線：%s", ws.remote_address)
        try:
            await Session(ws, engine).run()
        except ConnectionClosed:
            pass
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
