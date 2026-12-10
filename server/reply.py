"""語言模型回覆的處理：一邊收串流 JSON 一邊取出情緒與文字、切成句子、刪掉括號裡的旁白。

模型的輸出格式固定是 {"emotion": "情緒", "text": "回答內容"}（emotion 在前面，才能在第一句念出來前決定表情）。
"""
import json
import re

EMOTIONS = ["neutral", "happy", "excited", "surprise", "confused", "shy", "angry", "caring"]
FALLBACK_REPLY = "嗯…我不知道怎麼回答。"

SENTENCE_END = "。！？!?；;…\n"
FIRST_SPLIT = "，,、"              # 第一句遇到逗號就先切，讓第一段語音早點出來
FIRST_MIN_CHARS = 6


def normalize_emotion(emotion) -> str:
    """不在清單裡（或還沒有）的情緒一律當 neutral"""
    return emotion if emotion in EMOTIONS else "neutral"


def reply_json(emotion: str, text: str) -> str:
    """回覆 → 模型輸出格式的 JSON（放進對話記憶、示範對話）"""
    return json.dumps({"emotion": emotion, "text": text}, ensure_ascii=False)


# ───────── 括號旁白 ─────────
_PARENS = re.compile(r"（[^（）]*）|\([^()]*\)|【[^【】]*】|\[[^\[\]]*\]|\*[^*]*\*")
_OPEN = re.compile(r"[（(【\[*][^）)】\]*]*$")


def strip_asides(text: str, final: bool = False) -> str:
    """刪掉括號裡的動作 / 旁白，例如「（悄悄說）」「(笑)」；還沒收完的括號先截掉，等關上再決定"""
    text = _PARENS.sub("", text)
    if not final:
        text = _OPEN.sub("", text)
    return text


# ───────── JSON 解析 ─────────
def parse_reply(raw: str) -> tuple[str, str]:
    """完整的模型輸出 → (text, emotion)；格式不對就整段當回答、情緒 neutral"""
    try:
        data = json.loads(raw)
        text = str(data.get("text", "")).strip()
        emotion = str(data.get("emotion", "neutral")).strip().lower()
    except (json.JSONDecodeError, AttributeError):
        text, emotion = raw.strip(), "neutral"
    return text or FALLBACK_REPLY, normalize_emotion(emotion)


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
        return self.text.strip() or FALLBACK_REPLY, normalize_emotion(self.emotion)


_ESC = {'"': '"', "\\": "\\", "/": "/", "b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t"}


def _json_string_prefix(raw: str, i: int) -> tuple[str, bool]:
    """從 raw[i] 開始解 JSON 字串內容（可能還沒收完）；回傳 (目前解出的文字, 是否已遇到結尾引號)"""
    out = []
    while i < len(raw):
        c = raw[i]
        if c == '"':
            return "".join(out), True
        if c != "\\":
            out.append(c)
            i += 1
            continue
        if i + 1 >= len(raw):                        # 跳脫字元還沒收完
            break
        e = raw[i + 1]
        if e != "u":
            out.append(_ESC.get(e, e))
            i += 2
            continue
        if i + 6 > len(raw):                         # \uXXXX 還沒收完
            break
        try:
            out.append(chr(int(raw[i + 2:i + 6], 16)))
        except ValueError:
            pass
        i += 6
    return "".join(out), False


# ───────── 切句 ─────────
class SentenceSplitter:
    """把逐漸變長的回答切成句子：遇到句尾標點就切；第一句夠長時遇到逗號也先切"""

    def __init__(self):
        self.pos = 0
        self.count = 0

    def take(self, text: str, final: bool = False) -> list[str]:
        out = []
        for i in range(self.pos, len(text)):
            c = text[i]
            seg_len = i + 1 - self.pos
            if c in SENTENCE_END or (self.count == 0 and c in FIRST_SPLIT and seg_len >= FIRST_MIN_CHARS):
                self._emit(text[self.pos:i + 1], out)
                self.pos = i + 1
        if final and self.pos < len(text):
            self._emit(text[self.pos:], out)
            self.pos = len(text)
        return out

    def _emit(self, seg: str, out: list):
        seg = seg.strip()
        if any(ch.isalnum() for ch in seg):      # 只有標點的片段不用念
            out.append(seg)
            self.count += 1
