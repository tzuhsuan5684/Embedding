"""實驗共用工具：序列埠記錄（主機時間戳）、edge-tts 合成快取、從內建喇叭播放、從內建麥克風錄音。"""
import asyncio, hashlib, os, re, threading, time, wave, json
import numpy as np
import serial, sounddevice as sd

RATE = 16000
HERE = os.path.dirname(os.path.abspath(__file__))
TTS_DIR = os.path.join(HERE, "tts"); os.makedirs(TTS_DIR, exist_ok=True)   # 合成語音快取（不進 git）
DATA = os.path.join(HERE, "data"); os.makedirs(DATA, exist_ok=True)
OUT_DEV = "MacBook Pro的揚聲器"
IN_DEV = "MacBook Pro的麥克風"
PLAY_RATE = 48000


class Board:
    def __init__(self, port=os.environ.get("ROBOT_PORT", "/dev/cu.usbmodem101")):
        self.s = serial.Serial(port, 115200, timeout=0.05)
        self.lines = []           # (t, text)
        self.lock = threading.Lock()
        self.stop = False
        self.buf = b""
        self.th = threading.Thread(target=self._run, daemon=True); self.th.start()
        self.log = open(os.path.join(HERE, "serial.log"), "a", encoding="utf-8")

    def _run(self):
        while not self.stop:
            d = self.s.read(4096)
            if not d:
                continue
            self.buf += d
            while b"\n" in self.buf:
                ln, self.buf = self.buf.split(b"\n", 1)
                t = time.monotonic()
                txt = ln.decode("utf-8", "replace").rstrip("\r")
                with self.lock:
                    self.lines.append((t, txt))
                try:
                    self.log.write(f"{time.time():.3f} {txt}\n"); self.log.flush()
                except Exception:
                    pass

    def key(self, k):
        self.s.write(k.encode())

    def mark(self):
        with self.lock:
            return len(self.lines)

    def since(self, idx):
        with self.lock:
            return list(self.lines[idx:])

    def wait(self, pattern, idx, timeout):
        """從 idx 之後找第一行符合 pattern 的；回傳 (t, line) 或 None"""
        rx = re.compile(pattern)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for t, ln in self.since(idx):
                if rx.search(ln):
                    return t, ln
            time.sleep(0.02)
        return None

    def state(self):
        """最後一次狀態轉移的目標步驟"""
        for t, ln in reversed(self.since(0)):
            m = re.search(r"-> (S\d_\w+)", ln)
            if m:
                return m.group(1)
        return None

    def close(self):
        self.stop = True; self.th.join(1); self.s.close()


async def _tts(text, voice, rate):
    import edge_tts, miniaudio
    mp3 = bytearray()
    async for c in edge_tts.Communicate(text, voice, rate=rate).stream():
        if c["type"] == "audio":
            mp3 += c["data"]
    dec = miniaudio.decode(bytes(mp3), output_format=miniaudio.SampleFormat.SIGNED16, nchannels=1,
                           sample_rate=PLAY_RATE)
    return np.frombuffer(dec.samples, np.int16)


def tts(text, voice="zh-TW-HsiaoYuNeural", rate="+0%"):
    """合成（48 kHz int16），快取成 wav；頭尾靜音截掉"""
    key = hashlib.md5(f"{text}|{voice}|{rate}".encode()).hexdigest()[:12]
    path = os.path.join(TTS_DIR, key + ".wav")
    if os.path.exists(path):
        with wave.open(path) as w:
            return np.frombuffer(w.readframes(w.getnframes()), np.int16)
    for i in range(4):
        try:
            pcm = asyncio.run(_tts(text, voice, rate)); break
        except Exception:
            time.sleep(2)
    else:
        raise RuntimeError("tts failed")
    a = np.abs(pcm.astype(np.int32)); nz = np.where(a > 300)[0]
    pcm = pcm[max(nz[0] - 480, 0): nz[-1] + 480] if len(nz) else pcm
    with wave.open(path, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(PLAY_RATE); w.writeframes(pcm.tobytes())
    return pcm


def play(pcm, gain_db=0.0):
    """從內建喇叭播放（阻塞）；回傳 (開始, 結束) monotonic 時間"""
    x = pcm.astype(np.float32) / 32768 * 10 ** (gain_db / 20)
    x = np.clip(x, -1, 1)
    t0 = time.monotonic()
    sd.play(x, PLAY_RATE, device=OUT_DEV, blocking=True)
    t1 = time.monotonic()
    return t0, t1


class Rec:
    """內建麥克風背景錄音（量板子喇叭何時出聲）"""
    def __init__(self, rate=16000):
        self.rate = rate; self.chunks = []; self.t0 = None
        self.st = sd.InputStream(device=IN_DEV, channels=1, samplerate=rate, callback=self._cb, blocksize=320)

    def _cb(self, indata, frames, tinfo, status):
        if self.t0 is None:
            self.t0 = time.monotonic() - frames / self.rate
        self.chunks.append(indata[:, 0].copy())

    def __enter__(self):
        self.st.start(); return self

    def __exit__(self, *a):
        self.st.stop(); self.st.close()

    def audio(self):
        return np.concatenate(self.chunks) if self.chunks else np.zeros(0, np.float32)

    def env_db(self, win=0.02):
        a = self.audio(); n = int(self.rate * win)
        k = len(a) // n
        if k == 0:
            return np.zeros(0), np.zeros(0)
        e = np.sqrt(np.mean(a[:k * n].reshape(k, n) ** 2, axis=1) + 1e-12)
        return self.t0 + (np.arange(k) + 1) * win, 20 * np.log10(e)


def save_json(name, obj):
    with open(os.path.join(DATA, name), "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=1)
