"""伺服器端的小功能：計時器、報時、天氣、記住名字和喜好、查今天行程和提醒（資料在 schedule.py）。

server.py 拿到使用者說的話之後，先交給 Skills.handle()：
  * 計時、報時：直接回固定的句子（不經過語言模型，快又不會講錯），計時還會送 {"type":"timer"} 給 ESP32
  * 天氣、名字、喜好：補一段資料給語言模型，讓它用角色的口氣回答
只用 Python 標準函式庫；Windows 和 macOS 都能跑。
"""
import json
import logging
import os
import re
import time
import urllib.parse
import urllib.request
from dataclasses import dataclass, field
from datetime import datetime, timedelta

log = logging.getLogger("robot")

HERE = os.path.dirname(os.path.abspath(__file__))
MEMORY_FILE = os.path.join(HERE, "memory.json")
TIMER_MAX_S = 99 * 60             # ESP32 螢幕顯示 MM:SS，最多 99 分鐘


@dataclass
class SkillResult:
    reply: str | None = None      # 有值 = 直接念這句，不問語言模型
    emotion: str = "happy"
    send: dict | None = None      # 要另外送給 ESP32 的訊息（例如計時器）
    context: list[str] = field(default_factory=list)   # 補給語言模型的資料


# ───────── 中文數字 ─────────
_DIGIT = {"零": 0, "〇": 0, "一": 1, "二": 2, "兩": 2, "两": 2, "三": 3, "四": 4,
          "五": 5, "六": 6, "七": 7, "八": 8, "九": 9}
_NUM = r"[0-9]+|[零〇一二兩两三四五六七八九十百]+"


def cn_to_int(s: str) -> int | None:
    """「3」「十五」「二十」「一百零五」→ 整數；看不懂回 None"""
    if s.isdigit():
        return int(s)
    total = 0
    if "百" in s:
        a, s = s.split("百", 1)
        total += (_DIGIT.get(a, 1) if a else 1) * 100
    s = s.lstrip("零〇")
    if "十" in s:
        a, s = s.split("十", 1)
        if a and a not in _DIGIT:
            return None
        total += (_DIGIT[a] if a else 1) * 10
    if s:
        if s not in _DIGIT:
            return None
        total += _DIGIT[s]
    return total


def int_to_cn(n: int) -> str:
    """0–99 → 中文（給 TTS 念，例如 14 → 十四、20 → 二十）"""
    d = "零一二三四五六七八九"
    if n < 10:
        return d[n]
    tens, ones = divmod(n, 10)
    return ("" if tens == 1 else d[tens]) + "十" + (d[ones] if ones else "")


def parse_duration(text: str) -> int:
    """「三分鐘」「一分半」「90秒」「一個半小時」「半分鐘」→ 秒數；找不到回 0"""
    total = 0.0
    unit_s = {"小時": 3600, "鐘頭": 3600, "分鐘": 60, "分": 60, "秒鐘": 1, "秒": 1}
    pat = rf"({_NUM}|半)\s*個?\s*(半)?\s*(小時|鐘頭|分鐘|分|秒鐘|秒)(半)?"
    for m in re.finditer(pat, text):
        num, half1, unit, half2 = m.groups()
        n = 0.5 if num == "半" else cn_to_int(num)
        if n is None:
            continue
        if half1 or half2:
            n += 0.5
        total += n * unit_s[unit]
    return int(total)


def say_duration(sec: int) -> str:
    h, rest = divmod(sec, 3600)
    m, s = divmod(rest, 60)
    out = ""
    if h:
        out += ("兩" if h == 2 else int_to_cn(h)) + "小時"
    if m:
        out += int_to_cn(m) + "分" + ("" if s else "鐘")
    if s:
        out += int_to_cn(s) + "秒"
    return out or "零秒"


def say_time(t: datetime) -> str:
    """15:04 → 「下午三點零四分」（中文念法，TTS 才不會念錯）"""
    part = "凌晨" if t.hour < 5 else "早上" if t.hour < 9 else "上午" if t.hour < 12 \
        else "中午" if t.hour < 13 else "下午" if t.hour < 18 else "晚上"
    h = t.hour % 12 or 12
    hour = "兩" if h == 2 else int_to_cn(h)
    if t.minute == 0:
        return f"{part}{hour}點整"
    minute = ("零" if t.minute < 10 else "") + int_to_cn(t.minute)
    return f"{part}{hour}點{minute}分"


# ───────── 天氣（Open-Meteo：免費、不用註冊金鑰）─────────
_WMO = {0: "晴天", 1: "大致晴朗", 2: "多雲", 3: "陰天", 45: "有霧", 48: "有霧",
        51: "毛毛雨", 53: "毛毛雨", 55: "毛毛雨", 56: "毛毛雨", 57: "毛毛雨",
        61: "小雨", 63: "下雨", 65: "大雨", 66: "下雨", 67: "大雨",
        71: "下雪", 73: "下雪", 75: "大雪", 77: "下雪", 80: "陣雨", 81: "陣雨", 82: "大陣雨",
        85: "陣雪", 86: "陣雪", 95: "雷雨", 96: "雷雨", 99: "雷雨"}


class Weather:
    def __init__(self, city: str, lat: float, lon: float):
        self.city, self.lat, self.lon = city, lat, lon
        self._cache: tuple[float, dict] | None = None

    def _data(self) -> dict:
        """Open-Meteo 原始資料；10 分鐘內重複問用快取"""
        if self._cache and time.time() - self._cache[0] < 600:
            return self._cache[1]
        q = urllib.parse.urlencode({
            "latitude": self.lat, "longitude": self.lon, "timezone": "Asia/Taipei", "forecast_days": 2,
            "current": "temperature_2m,apparent_temperature,weather_code",
            "daily": "weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"})
        with urllib.request.urlopen(f"https://api.open-meteo.com/v1/forecast?{q}", timeout=4) as r:
            d = json.load(r)
        self._cache = (time.time(), d)
        return d

    @staticmethod
    def _desc(code) -> str:
        return _WMO.get(int(code), "天氣多變")

    def report(self) -> str:
        """給語言模型的完整天氣資料"""
        d = self._data()
        c, day = d["current"], d["daily"]
        return (f"{self.city}的天氣（即時資料）：現在{self._desc(c['weather_code'])}，{c['temperature_2m']:.0f} 度，"
                f"體感 {c['apparent_temperature']:.0f} 度；今天 {day['temperature_2m_min'][0]:.0f} 到 "
                f"{day['temperature_2m_max'][0]:.0f} 度，降雨機率 {day['precipitation_probability_max'][0]}%；"
                f"明天{self._desc(day['weather_code'][1])}，{day['temperature_2m_min'][1]:.0f} 到 "
                f"{day['temperature_2m_max'][1]:.0f} 度，降雨機率 {day['precipitation_probability_max'][1]}%。"
                "被問到天氣就根據這份資料回答，數字講整數；降雨機率 50% 以上提醒帶傘。")

    def short(self) -> str:
        """早安播報用的一句話，例如「中壢今天陰天，22 到 30 度，降雨機率百分之六十五，出門記得帶傘。」"""
        day = self._data()["daily"]
        rain = int(day["precipitation_probability_max"][0] or 0)
        text = (f"{self.city}今天{self._desc(day['weather_code'][0])}，{day['temperature_2m_min'][0]:.0f} 到 "
                f"{day['temperature_2m_max'][0]:.0f} 度，降雨機率百分之{int_to_cn(rain) if rain < 100 else '百'}")
        return text + ("，出門記得帶傘。" if rain >= 50 else "。")


# ───────── 記憶：名字和喜好（存在 memory.json，伺服器重開也記得）─────────
_STOP = "，。！？,.!? 、～~啦喔哦呀耶唷嘛吧啊了的"
_NOT_NAME = ("什麼", "誰", "你", "妳", "他", "她", "它", "名字")


class Memory:
    def __init__(self, path: str = MEMORY_FILE):
        self.path = path
        self.name: str | None = None
        self.likes: list[str] = []
        try:
            with open(path, encoding="utf-8") as f:
                d = json.load(f)
            self.name, self.likes = d.get("name"), list(d.get("likes", []))[-5:]
            log.info("記憶：名字 %s，喜歡 %s", self.name or "（還不知道）", "、".join(self.likes) or "（無）")
        except (FileNotFoundError, json.JSONDecodeError):
            pass

    def _save(self):
        with open(self.path, "w", encoding="utf-8") as f:
            json.dump({"name": self.name, "likes": self.likes}, f, ensure_ascii=False, indent=2)

    def set_name(self, name: str | None):
        """設定網頁直接改名字"""
        if name != self.name:
            self.name = name
            self._save()
            log.info("記憶：名字改成 %s", name or "（不知道）")

    def learn(self, text: str):
        """從使用者的話裡記下名字、喜好"""
        if re.search(r"忘[記掉]我(的名字|是誰|叫什麼)", text):
            self.name = None
            self._save()
            log.info("記憶：忘記名字")
            return
        m = re.search(r"(?:我叫|我的名字[是叫]|叫我|我是)([^，。！？,.!?\s]{1,6})", text)
        if m:
            name = m.group(1).rstrip(_STOP)
            # 「我是」容易誤判（我是學生、我是說…），只接受 2–4 個字、不像句子的
            if m.group(0).startswith("我是") and not (2 <= len(name) <= 4 and not re.search(r"[說在要想學生的不很真超好有沒都也還就會]", name)):
                name = ""
            if name and not name.startswith(_NOT_NAME) and name != self.name:
                self.name = name
                self._save()
                log.info("記憶：使用者叫 %s", name)
        m = re.search(r"我(?:最|很|超|好|也)?喜歡(?:吃|喝|玩|看|聽)?([^，。！？,.!?\s]{1,8})", text)
        if m:
            like = m.group(1).rstrip(_STOP)
            if like and not like.startswith(("你", "妳")) and like not in self.likes:
                self.likes = (self.likes + [like])[-5:]
                self._save()
                log.info("記憶：使用者喜歡 %s", like)

    def context(self, text: str) -> list[str]:
        out = []
        if self.name:
            out.append(f"使用者的名字是「{self.name}」，聊天時偶爾親切地叫對方的名字（不用每句都叫）；"
                       f"對方問「我是誰」就說出名字。")
        elif re.search(r"我是誰|我叫什麼|記得我", text):
            out.append("你還不知道使用者的名字，老實說不知道，並問對方叫什麼名字。")
        if self.likes:
            out.append(f"使用者說過喜歡：{'、'.join(self.likes)}；聊到相關話題可以提起。")
        return out


# ───────── 對外介面 ─────────
class Skills:
    _TIMER = re.compile(r"計時|倒數|定時|計時器|鬧鐘|提醒我")
    _TIMER_STOP = re.compile(r"取消|停止|關掉|不用|停掉|關閉")
    _TIME = re.compile(r"幾點|現在時間|什麼時間|時間是")
    _WEATHER = re.compile(r"天氣|下雨|會不會下|帶傘|雨傘|氣溫|溫度|幾度|冷不冷|熱不熱|好冷|好熱|出太陽")
    _AGENDA = re.compile(r"行程|課表|有課|什麼課|幾點.*課|要幹嘛|要做什麼|有什麼事|安排")
    _REMIND = re.compile(r"(吃藥|提醒).*(幾點|什麼|哪些|時間)|(幾點|什麼時候).*吃藥")

    def __init__(self, city: str, lat: float, lon: float, memory_file: str = MEMORY_FILE):
        self.weather = Weather(city, lat, lon)
        self.memory = Memory(memory_file)
        self.schedule = None                 # server.py 建好 Schedule 之後填進來

    def handle(self, text: str) -> SkillResult:
        """直接回答（計時、報時），或回傳要補給語言模型的資料（天氣、記憶）"""
        asks_reminders = bool(self.schedule and self._REMIND.search(text)) and parse_duration(text) == 0
        if self._TIMER.search(text) and not asks_reminders:
            if self._TIMER_STOP.search(text):
                return SkillResult("好，計時取消了。", "neutral", {"type": "timer", "seconds": 0})
            sec = min(parse_duration(text), TIMER_MAX_S)
            if sec > 0:
                return SkillResult(f"好！幫你計時{say_duration(sec)}，時間到我會叫你。", "happy",
                                   {"type": "timer", "seconds": sec})
            return SkillResult("要計時多久呢？可以說「計時三分鐘」。", "confused")
        if self.schedule and self._REMIND.search(text):
            return SkillResult(self.schedule.reminders_text(), "caring")
        if self.schedule and self._AGENDA.search(text) and "明天" in text:
            return SkillResult(self.schedule.agenda_text(datetime.now() + timedelta(days=1), "明天"), "happy")
        if self.schedule and self._AGENDA.search(text) and not re.search(r"昨天|後天|下週|下禮拜", text):
            return SkillResult(self.schedule.agenda_text(datetime.now()), "happy")
        if self._TIME.search(text) and len(text) <= 12:
            return SkillResult(f"現在是{say_time(datetime.now())}喔！", "happy")

        self.memory.learn(text)
        if self.memory.name and re.search(r"我是誰|我叫什麼|記得我|知道我是誰|我的名字", text) \
                and not re.search(r"我叫(?!什麼)|我的名字[是叫](?!什麼)", text):
            return SkillResult(f"你是{self.memory.name}呀！我當然記得你。", "happy")
        ctx = self.memory.context(text)
        if self._WEATHER.search(text):
            try:
                ctx.append(self.weather.report())
            except Exception as ex:                      # 沒網路、逾時
                log.warning("查天氣失敗：%s", ex)
                ctx.append("天氣資料現在查不到（網路有問題），老實說查不到，請對方等一下再問。")
        return SkillResult(context=ctx)
