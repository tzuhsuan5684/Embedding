"""生活作息與提醒：起床早安播報、行程（每週固定或指定日期）、定時提醒（吃藥…）、健康小提醒（坐直、走一走…）。

資料存在 schedule.json（個人資料，已 gitignore），用設定網頁（webui.py、web/index.html）編輯。
Schedule.due() 每隔幾秒被呼叫一次，回傳「現在該講的話」；server.py 再叫板子主動說出來。
星期的編號：0 = 星期一 … 6 = 星期日（和 Python datetime.weekday() 一樣）。

每一筆 item 的格式：
  行程   {"id", "type": "event",    "enabled", "title", "place", "repeat": "weekly"|"once", "days"|"date", "time",
          "leads": [30, 10]}                 ← 每一筆自己決定提前幾分鐘提醒（0 = 準時，1440 = 前一天）
  提醒   {"id", "type": "reminder", "enabled", "title", "category": "medicine"|"water"|"custom",
          "repeat", "days"|"date", "time"}   ← 準時提醒
  健康   {"id", "type": "interval", "enabled", "title", "category": "posture"|"walk"|"water"|"eyes"|"custom",
          "every": 30, "start": "09:00", "end": "18:00", "days"}   ← 時段內每隔幾分鐘提醒一次
"""
import json
import logging
import os
import random
import re
import threading
import uuid
from datetime import datetime, timedelta

from skills import int_to_cn, say_time

log = logging.getLogger("robot")

HERE = os.path.dirname(os.path.abspath(__file__))
SCHEDULE_FILE = os.path.join(HERE, "schedule.json")
WEEKDAY = "一二三四五六日"
FIRE_WINDOW = timedelta(minutes=3)      # 錯過幾分鐘內還是會補講（例如伺服器剛好在忙）
LEAD_CHOICES = (1440, 120, 60, 30, 15, 10, 5, 0)    # 前一天、2 小時、1 小時…準時
EVERY_CHOICES = (15, 20, 30, 45, 60, 90, 120)
ALL_DAYS = list(range(7))
WORK_DAYS = list(range(5))

# 健康小提醒：每次隨機挑一句，聽起來不會像機器
INTERVAL_LINES = {
    "posture": ["坐姿檢查！背打直、肩膀放鬆喔。", "偷偷看一下，你是不是又駝背了？坐直一點吧～",
                "抬頭挺胸！眼睛離螢幕遠一點點。"],
    "walk": ["已經坐很久囉，站起來伸個懶腰、走一走吧！", "休息一下！起來動一動，順便裝杯水再回來。",
             "腳腳說它想散步了，起來走個兩分鐘好不好？"],
    "water": ["喝水時間到！來一口水吧。", "你今天水喝夠了嗎？現在喝一點吧～", "記得補充水分，水壺在旁邊嗎？"],
    "eyes": ["讓眼睛休息一下，看看遠方二十秒吧。", "眨眨眼、看看窗外，眼睛會謝謝你的。"],
}
INTERVAL_EMOTION = {"posture": "happy", "walk": "excited", "water": "happy", "eyes": "caring"}

DEFAULT_INTERVALS = [
    {"type": "interval", "enabled": False, "title": "坐直", "category": "posture", "every": 30,
     "start": "09:00", "end": "18:00", "days": WORK_DAYS},
    {"type": "interval", "enabled": False, "title": "起來走一走", "category": "walk", "every": 60,
     "start": "09:00", "end": "18:00", "days": WORK_DAYS},
    {"type": "interval", "enabled": False, "title": "喝水", "category": "water", "every": 90,
     "start": "09:00", "end": "21:00", "days": ALL_DAYS},
    {"type": "interval", "enabled": False, "title": "讓眼睛休息", "category": "eyes", "every": 45,
     "start": "09:00", "end": "18:00", "days": WORK_DAYS},
]
DEFAULT = {
    "version": 2,
    "wake": [{"on": i < 5, "time": "07:30" if i < 5 else "09:00"} for i in range(7)],
    "items": DEFAULT_INTERVALS,
}

_HM = re.compile(r"^([01]\d|2[0-3]):[0-5]\d$")
_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


def _text(v, n=40) -> str:
    return str(v or "").replace("\n", " ").strip()[:n]


def _days(v) -> list[int]:
    return sorted({int(x) for x in (v or []) if str(x).isdigit() and 0 <= int(x) <= 6})


def _migrate_v1(d: dict) -> dict:
    """第一版的格式（weekly / reminders / once 分開、提前時間全部共用）→ 第二版"""
    leads = d.get("leads") or ([d["lead_minutes"]] if "lead_minutes" in d else [30, 10])
    items = [dict(type="event", title=e.get("title"), place=e.get("place", ""), repeat="weekly",
                  days=e.get("days"), time=e.get("time"), leads=leads) for e in d.get("weekly", [])]
    items += [dict(type="event", title=e.get("title"), place=e.get("place", ""), repeat="once",
                   date=e.get("date"), time=e.get("time"), leads=leads) for e in d.get("once", [])]
    items += [dict(type="reminder", title=r.get("text"), category="medicine" if "藥" in str(r.get("text")) else "custom",
                   repeat="weekly", days=r.get("days"), time=r.get("time")) for r in d.get("reminders", [])]
    return {"version": 2, "wake": d.get("wake"), "items": items + DEFAULT_INTERVALS}


def validate(d: dict) -> dict:
    """網頁送來的資料 → 檢查過、格式統一的 schedule；格式不對的那一筆直接丟掉"""
    if d.get("version") != 2:
        d = _migrate_v1(d)
    wake = list(d.get("wake") or []) + DEFAULT["wake"]
    out = {"version": 2,
           "wake": [{"on": bool(w.get("on")), "time": w["time"] if _HM.match(str(w.get("time", ""))) else "07:30"}
                    for w in wake[:7]],
           "items": []}
    for it in d.get("items", []):
        t, title = it.get("type"), _text(it.get("title"))
        if not title or t not in ("event", "reminder", "interval"):
            continue
        x = {"id": str(it.get("id") or uuid.uuid4().hex[:8])[:12], "type": t,
             "enabled": bool(it.get("enabled", True)), "title": title}
        if t == "interval":
            x["category"] = it.get("category") if it.get("category") in INTERVAL_LINES else "custom"
            every = int(it.get("every") or 30)
            x["every"] = every if every in EVERY_CHOICES else 30
            x["start"] = it["start"] if _HM.match(str(it.get("start", ""))) else "09:00"
            x["end"] = it["end"] if _HM.match(str(it.get("end", ""))) else "18:00"
            x["days"] = _days(it.get("days"))
        else:
            if not _HM.match(str(it.get("time", ""))):
                continue
            x["time"] = it["time"]
            x["repeat"] = "once" if it.get("repeat") == "once" else "weekly"
            if x["repeat"] == "once":
                if not _DATE.match(str(it.get("date", ""))):
                    continue
                x["date"] = it["date"]
            else:
                x["days"] = _days(it.get("days"))
            if t == "event":
                x["place"] = _text(it.get("place"), 30)
                x["leads"] = sorted({int(m) for m in it.get("leads", [30, 10])
                                     if str(m).isdigit() and int(m) in LEAD_CHOICES}, reverse=True)
            else:
                x["category"] = it.get("category") if it.get("category") in ("medicine", "water") else "custom"
        out["items"].append(x)
    return out


def _at(day: datetime, hm: str) -> datetime:
    h, m = map(int, hm.split(":"))
    return day.replace(hour=h, minute=m, second=0, microsecond=0)


def _say_hm(hm: str) -> str:
    return say_time(_at(datetime.now(), hm))


def _cn(n: int) -> str:
    return int_to_cn(n) if n < 100 else str(n)


def occurs_on(it: dict, day: datetime) -> bool:
    """這一筆（行程 / 定時提醒）在這一天有沒有"""
    if it["repeat"] == "once":
        return it["date"] == day.strftime("%Y-%m-%d")
    return day.weekday() in it["days"]


class Schedule:
    def __init__(self, skills, path: str = SCHEDULE_FILE):
        self.skills = skills                 # 用它的天氣和記憶（名字）
        self.path = path
        self.lock = threading.Lock()         # 網頁在另一個執行緒存檔
        self.fired: set[str] = set()
        try:
            with open(path, encoding="utf-8") as f:
                raw = json.load(f)
            self.data = validate(raw)
            if raw.get("version") != 2 or any("id" not in i for i in raw.get("items", [])):
                self.save(self.data)                     # 舊格式轉換後馬上存回去，每一筆的 id 才固定
                log.info("作息設定已轉換成新格式")
        except (FileNotFoundError, json.JSONDecodeError):
            self.data = validate(DEFAULT)
        n = {t: sum(1 for i in self.data["items"] if i["type"] == t and i["enabled"]) for t in ("event", "reminder", "interval")}
        log.info("作息：%d 個行程、%d 個定時提醒、%d 個健康小提醒（啟用中）", n["event"], n["reminder"], n["interval"])

    def snapshot(self) -> dict:
        with self.lock:
            return json.loads(json.dumps(self.data))

    def save(self, d: dict) -> dict:
        with self.lock:
            self.data = validate(d)
            with open(self.path, "w", encoding="utf-8") as f:
                json.dump(self.data, f, ensure_ascii=False, indent=2)
        log.info("作息已更新")
        return self.data

    def _hey(self) -> str:
        name = self.skills.memory.name
        return f"{name}，" if name else ""

    # ───────── 要說的話 ─────────
    def event_msg(self, it: dict, mins: int) -> tuple[str, str]:
        place = f"，在{it['place']}" if it.get("place") else ""
        if mins == 0:
            return f"{self._hey()}{it['title']}的時間到囉{place}！", "excited"
        if mins == 1440:
            return f"{self._hey()}先提醒你，明天{_say_hm(it['time'])}有{it['title']}{place}，記得先準備好喔。", "happy"
        when = {120: "再兩小時", 60: "再一小時"}.get(mins, f"再{_cn(mins)}分鐘")
        tail = "可以開始準備了。" if mins >= 30 else "該準備出發囉！"
        return f"{self._hey()}提醒你，{when}，{_say_hm(it['time'])}有{it['title']}{place}，{tail}", "excited"

    def reminder_msg(self, it: dict) -> tuple[str, str]:
        title = it["title"]
        if it.get("category") == "medicine" or "藥" in title:
            what = title if title.startswith("吃") else ("吃" + title if "藥" in title else f"吃{title}的藥")
            return f"{self._hey()}吃藥時間到囉！記得{what}喔。", "caring"
        if it.get("category") == "water":
            return f"{self._hey()}喝水時間到！來一口水吧。", "happy"
        return f"{self._hey()}提醒你，{title}的時間到囉！", "caring"

    def interval_msg(self, it: dict) -> tuple[str, str]:
        lines = INTERVAL_LINES.get(it.get("category"))
        if lines:
            return random.choice(lines), INTERVAL_EMOTION[it["category"]]
        return f"提醒你，{it['title']}！", "happy"

    # ───────── 查詢 ─────────
    def events_on(self, day: datetime) -> list[dict]:
        items = self.snapshot()["items"]
        return sorted((i for i in items if i["type"] == "event" and i["enabled"] and occurs_on(i, day)),
                      key=lambda i: i["time"])

    def agenda_text(self, day: datetime, label: str = "今天") -> str:
        ev = self.events_on(day)
        if not ev:
            return f"{label}沒有排行程，可以好好休息。"
        items = [f"{_say_hm(e['time'])}{e['title']}" + (f"，在{e['place']}" if e["place"] else "") for e in ev]
        return f"{label}的行程有：" + "；".join(items) + "。"

    def reminders_text(self) -> str:
        now = datetime.now()
        items = [i for i in self.snapshot()["items"] if i["enabled"]]
        rem = sorted((i for i in items if i["type"] == "reminder" and occurs_on(i, now)), key=lambda i: i["time"])
        itv = [i for i in items if i["type"] == "interval" and now.weekday() in i["days"]]
        parts = [f"{_say_hm(r['time'])}{r['title']}" for r in rem]
        every = {60: "一小時", 90: "一個半小時", 120: "兩小時"}
        parts += [f"每{every.get(i['every'], _cn(i['every']) + '分鐘')}提醒你{i['title']}" for i in itv]
        if not parts:
            return "今天沒有設定提醒喔，可以在設定網頁加上去。"
        return "今天我會提醒你：" + "；".join(parts) + "。"

    def briefing(self, now: datetime | None = None) -> str:
        """起床的早安播報：日期 → 天氣 → 今天行程 → 今天的提醒"""
        now = now or datetime.now()
        name = self.skills.memory.name
        parts = [f"早安{name}！" if name else "早安！",
                 f"今天是{int_to_cn(now.month)}月{int_to_cn(now.day)}日，星期{WEEKDAY[now.weekday()]}。"]
        try:
            parts.append(self.skills.weather.short())
        except Exception as ex:
            log.warning("早安播報查天氣失敗：%s", ex)
        parts.append(self.agenda_text(now))
        rem = [i for i in self.snapshot()["items"] if i["type"] == "reminder" and i["enabled"] and occurs_on(i, now)]
        if rem:
            parts.append(f"另外今天有{_cn(len(rem))}個提醒，時間到我會叫你。")
        return "".join(parts)

    # ───────── 時間到了沒 ─────────
    def due(self, now: datetime | None = None) -> list[tuple[str, str, str, int]]:
        """回傳現在該主動說的話：[(key, 要說的話, 表情, 最多等板子幾秒)]；同一件事只講一次"""
        now = now or datetime.now()
        d = self.snapshot()
        out = []

        def check(key: str, at: datetime, make, expire=600):
            key = f"{at:%Y-%m-%d %H:%M}|{key}"
            if key not in self.fired and at <= now < at + FIRE_WINDOW:
                self.fired.add(key)
                out.append((key, *make(), expire))

        w = d["wake"][now.weekday()]
        if w["on"]:
            check("wake", _at(now, w["time"]), lambda: (self.briefing(now), "happy"))
        for it in d["items"]:
            if not it["enabled"]:
                continue
            if it["type"] == "event":
                for mins in it["leads"]:                  # 每一筆自己的提前時間，例如 30 分鐘一次、10 分鐘再一次
                    ev_day = now + timedelta(minutes=mins)        # 提前一天的提醒：行程在明天
                    if occurs_on(it, ev_day):
                        at = _at(ev_day, it["time"]) - timedelta(minutes=mins)
                        check(f"event|{it['id']}|{mins}", at, lambda it=it, m=mins: self.event_msg(it, m))
            elif it["type"] == "reminder":
                if occurs_on(it, now):
                    check(f"rem|{it['id']}", _at(now, it["time"]), lambda it=it: self.reminder_msg(it))
            elif it["type"] == "interval" and now.weekday() in it["days"]:
                start, end = _at(now, it["start"]), _at(now, it["end"])
                k = int((now - start).total_seconds() // (it["every"] * 60))
                at = start + timedelta(minutes=it["every"] * k)
                if k >= 1 and at <= end:                  # 從開始時間「之後」每隔 every 分鐘一次
                    # 健康小提醒不重要：板子在忙就算了，最多等 2 分鐘
                    check(f"int|{it['id']}", at, lambda it=it: self.interval_msg(it), expire=120)

        # 同一時間好幾則：有行程 / 定時提醒就不講健康小提醒；健康小提醒撞在一起只講間隔最長的那一則
        def kind(o):                                      # key = "時間|種類|id…"
            return o[0].split("|")[1]

        main = [o for o in out if kind(o) != "int"]
        health = [o for o in out if kind(o) == "int"]
        if main:
            health = []
        elif len(health) > 1:
            every = {f"int|{i['id']}": i["every"] for i in d["items"] if i["type"] == "interval"}
            health = [max(health, key=lambda o: every.get(o[0].split("|", 1)[1], 0))]
        out = main + health

        if len(self.fired) > 2000:                        # 清掉兩天前的紀錄
            cut = (now - timedelta(days=2)).strftime("%Y-%m-%d")
            self.fired = {k for k in self.fired if k[:10] >= cut}
        return out

    def preview(self, kind: str = "", item_id: str = "") -> tuple[str, str]:
        """網頁的「試播」按鈕：不管時間，直接產生那一筆提醒的話"""
        if kind == "wake":
            return self.briefing(), "happy"
        if kind == "agenda":
            return self.agenda_text(datetime.now()), "happy"
        it = next((i for i in self.snapshot()["items"] if i["id"] == item_id), None)
        if not it:
            raise KeyError("找不到這一筆，先按儲存再試播")
        if it["type"] == "event":
            return self.event_msg(it, it["leads"][0] if it["leads"] else 0)
        if it["type"] == "reminder":
            return self.reminder_msg(it)
        return self.interval_msg(it)
