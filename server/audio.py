"""音訊小工具：音量計算、TTS 響度正規化、--save-audio 錄音存檔（除錯用）。

所有音訊都是 16 kHz、16-bit、單聲道 PCM（int16 numpy 陣列）。
"""
import csv
import glob
import logging
import os
import shutil
import wave
from datetime import datetime

import numpy as np

log = logging.getLogger("robot")

RATE = 16000

# TTS 響度：edge-tts 原始語音約 -20 dBFS，比提示音小 15 dB；拉到目標響度後再柔性限幅，避免破音
TTS_TARGET_DBFS = -14.0
TTS_PEAK = 0.89                   # 限幅上限（約 -1 dBFS）
TTS_KNEE = TTS_PEAK * 0.7         # 超過這裡才開始壓縮，其餘保持線性

RECORD_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "recordings")
RECORD_MIN_FREE_MB = 1024         # 硬碟剩不到 1 GB 就不存錄音


def dbfs(pcm: np.ndarray) -> float:
    """int16 音訊的 RMS 音量（dBFS，0 = 最大聲；說話通常在 -35 ~ -15）"""
    rms = float(np.sqrt(np.mean(pcm.astype(np.float32) ** 2))) if len(pcm) else 0.0
    return 20 * np.log10(max(rms, 1.0) / 32768)


def normalize_loudness(pcm: np.ndarray) -> np.ndarray:
    """int16 語音 → 拉到 TTS_TARGET_DBFS，超過 TTS_KNEE 的峰值用 tanh 柔性壓縮到 TTS_PEAK 以內"""
    x = pcm.astype(np.float32) / 32768.0
    rms = float(np.sqrt(np.mean(x ** 2))) if len(x) else 0.0
    if rms < 1e-4:                                   # 幾乎無聲：不放大雜訊
        return pcm
    x *= 10 ** (TTS_TARGET_DBFS / 20) / rms
    over = np.abs(x) > TTS_KNEE
    room = TTS_PEAK - TTS_KNEE
    x[over] = np.sign(x[over]) * (TTS_KNEE + room * np.tanh((np.abs(x[over]) - TTS_KNEE) / room))
    return (x * 32767).astype(np.int16)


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
