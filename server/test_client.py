"""不用接板子測試伺服器：假裝自己是 ESP32，把一句話送給 server.py，印出它聽到什麼、回什麼。

用法（先在另一個視窗啟動 python server.py 或 python server.py --mock）：
  python test_client.py "今天天氣怎麼樣"          用 edge-tts 把這句話念成語音再送出（需要網路）
  python test_client.py --wav 我的錄音.wav         送一個 16 kHz 單聲道 16-bit 的 wav 檔
  python test_client.py "講個笑話" --save reply.wav   另外把機器人的回答存成 wav，可以直接播放
  python test_client.py                            互動模式：一直輸入句子測試，Ctrl+C 結束（保留對話記憶）
  python test_client.py --text "計時三分鐘"         直接送文字（跳過語音辨識，測計時、天氣、記名字最快）
  --url ws://192.168.1.23:8765                     連到別台電腦上的伺服器（預設本機）

Windows 和 macOS 都能用，只需要 requirements.txt 的套件。
"""
import argparse
import asyncio
import json
import time
import wave

import numpy as np
from websockets.asyncio.client import connect

RATE = 16000
CHUNK = 3200                      # 和 ESP32 一樣每幀 0.1 秒


async def synthesize(text: str, voice: str) -> bytes:
    """edge-tts 念出 text → 16 kHz 單聲道 int16 PCM"""
    import edge_tts
    import miniaudio
    mp3 = bytearray()
    async for chunk in edge_tts.Communicate(text, voice).stream():
        if chunk["type"] == "audio":
            mp3 += chunk["data"]
    decoded = miniaudio.decode(bytes(mp3), output_format=miniaudio.SampleFormat.SIGNED16,
                               nchannels=1, sample_rate=RATE)
    return decoded.samples.tobytes()


def read_wav(path: str) -> bytes:
    with wave.open(path, "rb") as w:
        if w.getframerate() != RATE or w.getnchannels() != 1 or w.getsampwidth() != 2:
            raise SystemExit(f"{path} 要是 16 kHz、單聲道、16-bit 的 wav"
                             f"（目前 {w.getframerate()} Hz、{w.getnchannels()} 聲道、{w.getsampwidth() * 8}-bit）")
        return w.readframes(w.getnframes())


def save_wav(path: str, pcm: bytes):
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)


async def ask(ws, turn: int, pcm: bytes | None, save: str | None, text: str = ""):
    """送一輪 listen_start → 音訊 → listen_end（或直接送文字），印出伺服器的回應"""
    t0 = time.perf_counter()
    if pcm is None:
        await ws.send(json.dumps({"type": "text", "text": text, "id": turn}, ensure_ascii=False))
    else:
        await ws.send(json.dumps({"type": "listen_start", "id": turn}))
        for i in range(0, len(pcm), CHUNK):
            await ws.send(pcm[i:i + CHUNK])
        await ws.send(json.dumps({"type": "listen_end", "id": turn}))
    reply_audio = bytearray()
    while True:
        msg = await asyncio.wait_for(ws.recv(), 60)
        if isinstance(msg, bytes):
            reply_audio += msg
            continue
        m = json.loads(msg)
        dt = time.perf_counter() - t0
        if m["type"] == "stt":
            print(f"  {dt:4.1f}s 聽到：{m['text'] or '（沒聽到）'}")
            if not m["text"]:
                return
        elif m["type"] == "timer":
            print(f"  {dt:4.1f}s 計時：{m['seconds']} 秒" if m["seconds"] else f"  {dt:4.1f}s 取消計時")
        elif m["type"] == "reply":
            print(f"  {dt:4.1f}s 回覆 [{m['emotion']}]：{m['text']}…（第一句，完整回答看伺服器視窗）")
        elif m["type"] == "error":
            print(f"  {dt:4.1f}s 錯誤：{m['message']}")
            return
        elif m["type"] == "tts_end":
            pcm16 = np.frombuffer(bytes(reply_audio), np.int16).astype(np.float32)
            rms = 20 * np.log10(max(np.sqrt(np.mean(pcm16 ** 2)) if len(pcm16) else 0, 1) / 32768)
            print(f"  {dt:4.1f}s 語音結束：{len(reply_audio) / 2 / RATE:.1f} 秒，音量 {rms:.1f} dBFS")
            if save:
                save_wav(save, bytes(reply_audio))
                print(f"  已存成 {save}")
            return


async def main():
    ap = argparse.ArgumentParser(description="不用接板子測試 server.py")
    ap.add_argument("text", nargs="?", help="要問的話（省略 = 互動模式）")
    ap.add_argument("--wav", help="改送這個 wav 檔（16 kHz 單聲道 16-bit）")
    ap.add_argument("--save", help="把機器人的回答語音存成這個 wav 檔")
    ap.add_argument("--url", default="ws://127.0.0.1:8765", help="伺服器位址")
    ap.add_argument("--voice", default="zh-TW-HsiaoYuNeural", help="念問題用的 edge-tts 聲音")
    ap.add_argument("--text", dest="text_only", action="store_true", help="直接送文字，不轉成語音（跳過語音辨識）")
    args = ap.parse_args()

    async with connect(args.url, max_size=2 ** 22) as ws:
        print(f"已連上 {args.url}")
        if args.wav or args.text:
            if args.text and not args.wav:
                pcm = None if args.text_only else await synthesize(args.text, args.voice)
            else:
                pcm = read_wav(args.wav)
            print(f"問：{args.wav or args.text}")
            await ask(ws, 1, pcm, args.save, args.text or "")
            return
        turn = 0
        while True:
            text = (await asyncio.to_thread(input, "問：")).strip()
            if text:
                turn += 1
                pcm = None if args.text_only else await synthesize(text, args.voice)
                await ask(ws, turn, pcm, args.save, text)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except (KeyboardInterrupt, EOFError):
        pass
