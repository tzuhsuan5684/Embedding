// robot.h - GRAFCET 狀態機（對應計劃書）：事件、轉移條件、步驟動作、本機指令、摸頭
//
// 事件來源：
//   * 喚醒詞 / BOOT 鍵 / 語音指令 / 觸控 / 網路 / 序列埠 → post() 放進佇列
//   * 步驟內的計時器 → 到期時在 robot_tick() 直接處理（不經佇列，換步驟後不會留下過期事件）
//
// ── 表情觸發總表 ──────────────────────────────────────────────
//  開機 S0          驚訝 1.2 秒 → 待機
//  待機 S1          待機（藍燈）；沒網路 → 離線表情（紅燈）；閒置 60 秒 → 睡覺
//  喚醒 S2          說喚醒詞或按 BOOT 鍵 → 聆聽（綠燈）；若在睡覺 → 先驚訝 0.7 秒再聆聽；6 秒沒開口 → 回待機
//  本機指令 S3      開心一點→開心 | 生氣→生氣 | 睡覺→睡覺 | 起床→驚訝→待機
//                   大聲一點→興奮 | 小聲一點→害羞 | 安靜→害羞 | 現在幾點→說話
//                   聽不懂（STT 空白）→困惑 | 網路恢復→興奮
//  上傳/等待 S4,S5  思考（黃燈）；上傳 8 秒沒完成或 10 秒沒回覆 → 離線；筆電說沒聽到內容 → 困惑
//  說話 S6          依 reply.emotion：neutral→說話 | happy | excited | surprise |
//                   confused | shy | angry（對應表情，未知字串→說話）；播放筆電的 TTS 語音
//                   說話中按 BOOT 鍵 → 打斷，直接重新聆聽
//  連續對話       喚醒一次可以一直講：本機指令演完、或回答講完，會自動再聆聽（叮咚），
//                   6 秒沒開口才回待機。「睡覺」指令、網路恢復的歡呼不會接著聆聽。
//  隨時喚醒         除了開機動畫，任何步驟說喚醒詞或按 BOOT 鍵都直接進聆聽（不必等表情演完、等回覆）
//  離線 S7          離線表情 + 紅燈，2.5 秒後回待機（待機仍維持離線表情直到網路恢復）
//  摸頭 S8          開心 | 睡覺中被摸→驚訝→開心 | 4 秒內連摸 4 下→生氣（生氣中不理會觸摸）
#pragma once
#include <Arduino.h>
#include "commands.h"
#include "face.h"
#include "speaker.h"
#include "sr.h"
#include "timer.h"

// ───────── 事件與狀態 ─────────
typedef enum { EV_WAKE, EV_CMD_HIT, EV_CMD_MISS, EV_UPLOAD_DONE, EV_REPLY_OK, EV_TTS_END,
               EV_TIMEOUT, EV_TOUCH, EV_DONE, EV_NOSPEECH, EV_WIFI_UP, EV_WIFI_DOWN } evt_t;
struct Event {
  evt_t type;
  int cmd;              // EV_CMD_HIT 的指令編號
  uint32_t session;     // 語音結果所屬的聆聽編號；0 = 非語音來源（例如鍵盤模擬）
};
typedef enum { S0_INIT, S1_IDLE, S2_LISTEN, S3_LOCAL_ACT, S4_UPLOAD,
               S5_WAIT_REPLY, S6_SPEAK, S7_OFFLINE, S8_TOUCH } step_t;
static const char *const kStepName[] = {"S0_INIT", "S1_IDLE", "S2_LISTEN", "S3_LOCAL_ACT", "S4_UPLOAD",
                                        "S5_WAIT_REPLY", "S6_SPEAK", "S7_OFFLINE", "S8_TOUCH"};

struct Reply {
  char emotion[16];
  char text[256];       // 中文 UTF-8 一個字 3 bytes，約 80 字
  bool sim;             // 鍵盤模擬的回覆（沒有 TTS 語音，S6 用固定 3 秒）
};

static const uint32_t kSleepAfterMs     = 60000;
static const uint32_t kUploadTimeoutMs  = 8000;    // S4 上傳錄音的上限
static const uint32_t kReplyTimeoutMs   = 10000;   // S5 等筆電回覆的上限（計劃書：10 秒內顯示離線）
static const uint32_t kSpeakTimeoutMs   = 30000;   // S6 保險：沒收到 tts_end 也回待機

// F3 問答（ws.h 實作）
static bool ws_enabled();
static void ws_begin_turn(uint32_t turn);
static void ws_cancel();

// ───────── 狀態 ─────────
static FaceEngine face;
static Reply reply = {"neutral", "", true};
static bool wifiOk = true;               // 網路是否可用（由 net.h 更新：WiFi 連上，且有設伺服器時 WebSocket 也連上）
static int  volume = 0;                  // 喇叭音量 0~10；預設靜音，說「大聲一點」打開
static OneShot ovTimeTimer, ovVolTimer;  // 疊在臉上的「時間 / 音量條」顯示期間

static QueueHandle_t evt_q;
static step_t step = S0_INIT;
static int  lastCmd = 0;
static bool asleep = false;              // 睡覺中（待機的一種）
static uint32_t srSession = 0;           // 目前這次聆聽的編號
static uint32_t lastActivity = 0;
static bool convo = false;               // 對話中：本機指令/回答結束後自動再聆聽（進 S2 開始，回待機/離線結束）

static OneShot stepTimer;  static evt_t stepTimerEv;   // 步驟逾時 / 完成
static OneShot faceTimer;  static Face  nextFace;      // 延遲換臉
static Face baseFace = FACE_IDLE;                      // 目前步驟應該顯示的表情

static void post(evt_t type, int cmd = 0, uint32_t session = 0) {
  Event e = {type, cmd, session};
  if (xQueueSend(evt_q, &e, 0) != pdTRUE) Con.println("事件佇列已滿，事件遺失");
}

// F1/F2 辨識結果 → 事件（在 sr 任務裡呼叫）
void sr_on_wake()                         { post(EV_WAKE); }
void sr_on_hit(int cmd, uint32_t session) { post(EV_CMD_HIT, cmd, session); }
void sr_on_miss(uint32_t session)         { post(EV_CMD_MISS, 0, session); }

// ───────── 小工具：表情、計時器、狀態燈 ─────────
static void face_set(Face f) { baseFace = f; face.set(f); }
static void face_then(Face a, uint32_t ms, Face b) { face.set(a); baseFace = nextFace = b; faceTimer.start(ms); }
static void start_timer(uint32_t ms, evt_t e) { stepTimerEv = e; stepTimer.start(ms); }

// 狀態燈 F6（板載 RGB，GPIO48）
enum { BLUE, GREEN, YELLOW, RED };
static void led_set(int c) {
  static const uint8_t rgb[4][3] = {{0, 0, 24}, {0, 24, 0}, {24, 18, 0}, {28, 0, 0}};
  rgbLedWrite(48, rgb[c][0], rgb[c][1], rgb[c][2]);
}

// reply.emotion → 表情
static Face emotionFace(const char *s) {
  static const struct { const char *name; Face face; } map[] = {
    {"happy", FACE_HAPPY}, {"excited", FACE_EXCITED}, {"surprise", FACE_SURPRISE},
    {"confused", FACE_CONFUSED}, {"shy", FACE_SHY}, {"angry", FACE_ANGRY}};
  for (auto &m : map) if (!strcmp(s, m.name)) return m.face;
  return FACE_SPEAK;                     // neutral 或未知字串
}

// ───────── S3：本機指令 → 表情 ─────────
static void show_and_done(Face f, uint32_t ms) { face_set(f); start_timer(ms, EV_DONE); }
static void set_volume(int v, Face f) {
  volume = constrain(v, 0, 10);
  spk_set_volume(volume);
  spk_play(SND_VOLUME);                  // 用新音量響一聲讓人聽到大小（音量 0 就沒聲音）
  ovVolTimer.start(2200);
  show_and_done(f, 2200);
}

static void run_local_command(int cmd) {
  if (cmd < 0 || cmd >= CMD_ALL) cmd = CMD_CONFUSED;
  Con.printf("  本機指令: %s\n", kCmdName[cmd]);
  switch (cmd) {
    case CMD_HAPPY:    spk_play(SND_HAPPY); show_and_done(FACE_HAPPY, 2500); break;
    case CMD_ANGRY:    spk_play(SND_ANGRY); show_and_done(FACE_ANGRY, 2500); break;
    case CMD_SLEEP:    spk_play(SND_SLEEP); asleep = true; show_and_done(FACE_SLEEP, 600); break;
    case CMD_WAKEUP:   spk_play(SND_SURPRISE); asleep = false; face_then(FACE_SURPRISE, 900, FACE_IDLE); start_timer(1300, EV_DONE); break;
    case CMD_LOUD:     set_volume(volume + 2, FACE_EXCITED); break;
    case CMD_SOFT:     set_volume(volume - 2, FACE_SHY); break;
    case CMD_QUIET:    set_volume(0, FACE_SHY); break;
    case CMD_TIME:     spk_play(SND_OK); ovTimeTimer.start(4000); show_and_done(FACE_SPEAK, 4000); break;   // 語音報時要有中文語音，之後由筆電 TTS 或預錄音檔做
    case CMD_CONFUSED: spk_play(SND_CONFUSED); show_and_done(FACE_CONFUSED, 1800); break;
    case CMD_REJOICE:  spk_play(SND_HAPPY); show_and_done(FACE_EXCITED, 1500); break;
  }
}

// ───────── S8：摸頭 ─────────
static bool touchAnnoyed = false;        // 正在因為被摸太多次而生氣
static void run_touch() {
  static uint32_t taps[4];
  static int tapN = 0;
  uint32_t now = millis();
  taps[tapN % 4] = now;
  tapN++;
  touchAnnoyed = !asleep && tapN >= 4 && now - taps[tapN % 4] < 4000;     // taps[tapN % 4] = 最近 4 下中最舊的
  if (asleep) {
    spk_play(SND_SURPRISE); asleep = false; face_then(FACE_SURPRISE, 800, FACE_HAPPY); start_timer(3200, EV_DONE);
  } else if (touchAnnoyed) {
    spk_play(SND_ANGRY); show_and_done(FACE_ANGRY, 2200); tapN = 0;
  } else {
    spk_play(SND_GIGGLE); show_and_done(FACE_HAPPY, 2500);
  }
}

// ───────── GRAFCET：步驟動作（進入步驟時執行一次）─────────
static void action() {
  switch (step) {
    case S0_INIT:       spk_play(SND_BOOT); face_then(FACE_SURPRISE, 1200, FACE_IDLE); start_timer(1500, EV_DONE); break;
    case S1_IDLE:
      convo = false;
      if (asleep)       { face_set(FACE_SLEEP);   led_set(BLUE); }
      else if (!wifiOk) { face_set(FACE_OFFLINE); led_set(RED);  }
      else              { face_set(FACE_IDLE);    led_set(BLUE); }
      break;
    case S2_LISTEN:
      convo = true;
      if (asleep) { asleep = false; face_then(FACE_SURPRISE, 700, FACE_LISTEN); }
      else face_set(FACE_LISTEN);
      spk_play(SND_WAKE);                // 叮咚：提示可以開始說話（播放時辨識會暫停，約 0.3 秒）
      led_set(GREEN); start_timer(6000, EV_TIMEOUT); srSession = sr_start(); break;
    case S3_LOCAL_ACT:  run_local_command(lastCmd); break;
    case S4_UPLOAD:     face_set(FACE_THINK); led_set(YELLOW);
                        if (ws_enabled()) { start_timer(kUploadTimeoutMs, EV_TIMEOUT); ws_begin_turn(srSession); }
                        else start_timer(400, EV_UPLOAD_DONE);            // 沒設伺服器：模擬上傳，回覆用鍵盤 y / g
                        break;
    case S5_WAIT_REPLY: face_set(FACE_THINK); led_set(YELLOW); start_timer(kReplyTimeoutMs, EV_TIMEOUT); break;
    case S6_SPEAK:      face_set(emotionFace(reply.emotion)); led_set(BLUE);
                        // 真的回覆：TTS 播完由 ws_poll() 送 EV_TTS_END，計時器只是保險；模擬回覆：3 秒
                        start_timer(reply.sim ? 3000 : kSpeakTimeoutMs, EV_TTS_END); break;
    case S7_OFFLINE:    convo = false; spk_play(SND_OFFLINE); face_set(FACE_OFFLINE); led_set(RED); start_timer(2500, EV_DONE); break;
    case S8_TOUCH:      run_touch(); break;
  }
}

// 進入步驟（含重新進入同一步驟）：取消舊計時 → 執行動作
static void enter(step_t next) {
  if (step == S2_LISTEN && next != S2_LISTEN) sr_stop();     // 離開聆聽就停止辨識
  bool inQA = step == S4_UPLOAD || step == S5_WAIT_REPLY || step == S6_SPEAK;
  bool toQA = next == S4_UPLOAD || next == S5_WAIT_REPLY || next == S6_SPEAK;
  if (inQA && !toQA) {                                       // 離開問答：不再接收這輪的訊息、停止播放
    ws_cancel();
    spk_stop();
  }
  if (next != step) Con.printf("%s -> %s\n", kStepName[step], kStepName[next]);
  step = next;
  stepTimer.stop(); faceTimer.stop();
  action();
}

// ───────── GRAFCET：轉移條件（回傳 true = 要進入 next）─────────
static bool transition(const Event &e, step_t &next) {
  const evt_t ev = e.type;
  switch (step) {
    case S0_INIT:
      if (ev == EV_DONE) { next = S1_IDLE; return true; }
      break;
    case S1_IDLE:
      if (ev == EV_WAKE)      { next = S2_LISTEN;  return true; }
      if (ev == EV_TOUCH)     { next = S8_TOUCH;   return true; }
      if (ev == EV_WIFI_DOWN) { next = S7_OFFLINE; return true; }
      if (ev == EV_WIFI_UP)   { lastCmd = CMD_REJOICE; next = S3_LOCAL_ACT; return true; }
      break;
    case S2_LISTEN:
      if (ev == EV_CMD_HIT)   { lastCmd = e.cmd; next = S3_LOCAL_ACT; return true; }
      if (ev == EV_CMD_MISS)  { next = wifiOk ? S4_UPLOAD : S7_OFFLINE; return true; }
      if (ev == EV_TIMEOUT)   { next = S1_IDLE; return true; }
      break;
    case S4_UPLOAD:
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }    // 想重講：放棄這輪，直接重新聆聽
      if (ev == EV_UPLOAD_DONE) { next = S5_WAIT_REPLY; return true; }
      if (ev == EV_TIMEOUT || ev == EV_WIFI_DOWN) { next = S7_OFFLINE; return true; }
      break;
    case S5_WAIT_REPLY:
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }
      if (ev == EV_REPLY_OK)  { next = S6_SPEAK; return true; }
      if (ev == EV_NOSPEECH)  { lastCmd = CMD_CONFUSED; next = S3_LOCAL_ACT; return true; }
      if (ev == EV_TIMEOUT || ev == EV_WIFI_DOWN) { next = S7_OFFLINE; return true; }
      break;
    case S6_SPEAK:
      if (ev == EV_TTS_END)   { next = convo ? S2_LISTEN : S1_IDLE; return true; }   // 講完接著聽下一句
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }    // 打斷說話，直接重新聆聽
      if (ev == EV_WIFI_DOWN) { next = S7_OFFLINE; return true; }
      break;
    case S3_LOCAL_ACT:
      if (ev == EV_DONE) {                                  // 對話中 → 接著聽下一句；睡覺、歡呼不接
        next = (convo && lastCmd != CMD_SLEEP && lastCmd != CMD_REJOICE) ? S2_LISTEN : S1_IDLE;
        return true;
      }
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }    // 表情演完前就可以下一句，不用等
      break;
    case S7_OFFLINE:
      if (ev == EV_DONE)      { next = S1_IDLE; return true; }
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }    // 離線也能用本機指令
      if (ev == EV_WIFI_UP)   { lastCmd = CMD_REJOICE; next = S3_LOCAL_ACT; return true; }
      break;
    case S8_TOUCH:
      if (ev == EV_DONE)      { next = S1_IDLE; return true; }
      if (ev == EV_WAKE)      { next = S2_LISTEN; return true; }
      if (ev == EV_TOUCH && !touchAnnoyed) { next = S8_TOUCH; return true; }   // 連續摸頭：重新進入以累計次數
      break;
  }
  return false;
}

static void dispatch(const Event &e) {
  if (e.session && e.session != srSession) return;     // 上一次聆聽遲到的語音結果
  lastActivity = millis();
  step_t next;
  if (transition(e, next)) enter(next);
}

// ───────── 對外介面 ─────────
static void robot_init() { evt_q = xQueueCreate(16, sizeof(Event)); }

static void robot_start() {
  lastActivity = millis();
  spk_set_volume(volume);
  action();                              // 進入 S0_INIT
}

static void robot_tick() {
  Event e;
  while (xQueueReceive(evt_q, &e, 0) == pdTRUE) dispatch(e);

  if (stepTimer.expired()) dispatch({stepTimerEv, 0, 0});
  if (faceTimer.expired()) face.set(nextFace);

  // 閒置太久 → 睡覺
  if (step == S1_IDLE && !asleep && wifiOk && millis() - lastActivity > kSleepAfterMs) {
    asleep = true;
    Con.println("閒置 → 睡覺");
    enter(S1_IDLE);
  }
}

// 除錯表情結束後，換回目前步驟的表情
static void robot_restore_face() { face.set(baseFace); }
