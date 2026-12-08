"""作息設定網頁：同一個 WiFi 的手機或電腦用瀏覽器打開 http://<筆電 IP>:8080，設定起床時間、課表、吃藥提醒、單次行程。

只用 Python 標準函式庫（http.server），在另一個執行緒跑，不影響語音伺服器。
  GET  /                 設定頁（web/index.html）
  GET  /api/state        目前的設定、名字、今天行程、板子是否連線
  POST /api/save         {"schedule": {...}, "name": "小明"} → 存檔
  POST /api/preview      {"kind": "wake|agenda"} 或 {"id": "某一筆的 id"} → 叫板子立刻講出來（試播）
"""
import asyncio
import json
import logging
import os
import threading
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

log = logging.getLogger("robot")
PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "web", "index.html")


def start_webui(host: str, port: int, engine, loop: asyncio.AbstractEventLoop, lan_ip: str = ""):
    sched, memory = engine.schedule, engine.skills.memory

    def state() -> dict:
        return {"schedule": sched.snapshot(), "name": memory.name or "", "likes": memory.likes,
                "city": engine.skills.weather.city, "today": sched.agenda_text(datetime.now()),
                "connected": engine.board_connected(), "now": datetime.now().strftime("%Y-%m-%d %H:%M")}

    class Handler(BaseHTTPRequestHandler):
        def _send(self, code: int, body: bytes, ctype: str):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _json(self, obj, code=200):
            self._send(code, json.dumps(obj, ensure_ascii=False).encode("utf-8"), "application/json; charset=utf-8")

        def _body(self) -> dict:
            n = int(self.headers.get("Content-Length") or 0)
            if n > 200_000:
                raise ValueError("資料太大")
            return json.loads(self.rfile.read(n).decode("utf-8") or "{}")

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                with open(PAGE, "rb") as f:
                    self._send(200, f.read(), "text/html; charset=utf-8")
            elif self.path == "/api/state":
                self._json(state())
            else:
                self._send(404, b"not found", "text/plain")

        def do_POST(self):
            try:
                body = self._body()
                if self.path == "/api/save":
                    sched.save(body.get("schedule", {}))
                    memory.set_name(str(body.get("name", "")).strip()[:6] or None)
                    self._json(state())
                elif self.path == "/api/preview":
                    text, emotion = sched.preview(str(body.get("kind", "")), str(body.get("id", "")))
                    loop.call_soon_threadsafe(engine.spawn, engine.announce(text, emotion, "試播"))
                    self._json({"text": text, "connected": engine.board_connected()})
                else:
                    self._send(404, b"not found", "text/plain")
            except (ValueError, KeyError, IndexError, json.JSONDecodeError) as ex:
                self._json({"error": str(ex)}, 400)

        def log_message(self, *args):          # 不要每個請求都印一行
            pass

    httpd = ThreadingHTTPServer((host, port), Handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    if host == "0.0.0.0":
        log.info("作息設定網頁：http://%s:%d （手機連同一個 WiFi 就能開；這台筆電也可以用 http://localhost:%d）",
                 lan_ip or "<筆電 IP>", port, port)
    else:
        log.info("作息設定網頁：http://%s:%d （只有這台筆電能開）", "localhost" if host == "127.0.0.1" else host, port)
    return httpd
