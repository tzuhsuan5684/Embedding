// RobotFace - 桌面語音機器人
// Board: ESP32-S3-DevKitC-1 (N16R8)，ESP-IDF + arduino-esp32 + esp-sr。
//
// 已完成：F1 喚醒詞 + BOOT 鍵、F2 本機中文指令、F3 問答（ESP32 端；筆電伺服器在 ../server）、
//         F4 表情與觸控、F5 喇叭與離線降級、F6 狀態燈、GRAFCET 狀態機。
// 未完成：字幕。沒有硬體或伺服器時，可用序列埠鍵盤「模擬事件」（見 console.h）。
//
//   robot.h    狀態機、本機指令、摸頭（表情觸發總表在這裡）
//   speaker.h  喇叭播放（提示音、PCM 串流）
//   sr.h       麥克風 + MultiNet 自訂喚醒詞與指令辨識（喚醒詞在這裡改）
//   net.h      WiFi 連線狀態、SNTP 校時
//   ws.h       F3 問答：WebSocket 上傳錄音、接收回覆與 TTS 語音
//   console.h  序列埠模擬事件與表情除錯
//   dualserial.h 序列埠輸出 Con（UART 孔與 USB 孔都通）
//   face.h     表情引擎    overlay.h  時間/音量疊圖    lcd.h  螢幕與觸控驅動

#include <Arduino.h>
#include "dualserial.h"
#include "lcd.h"
#include "face.h"
#include "overlay.h"
#include "robot.h"
#include "net.h"
#include "console.h"

static_assert(LCD_BAND_W == FACE_RW, "帶狀緩衝寬度要等於臉框寬度");

#define PIN_BOOT 0       // 板載 BOOT 鍵（開機後當一般按鍵，按下 = LOW）

// BOOT 鍵：按下瞬間送 WAKE 事件（30ms 去彈跳）
static void button_poll() {
  static bool wasDown = false;
  static uint32_t lastChange = 0;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down == wasDown || millis() - lastChange < 30) return;
  lastChange = millis();
  wasDown = down;
  if (down) post(EV_WAKE);
}

// 觸控（每 30ms 輪詢）：濾掉雜訊再送 TOUCH 事件
//   * 讀值要合理：剛好 1 根手指、座標在螢幕內（雜訊常讀到 fingers=0xFF 或座標亂跳）
//   * 連續 kTouchDownPolls 次都按著才算一下（擋掉單次跳動）
//   * 放開要持續 kTouchUpMs 才能算下一下（擋掉按著時讀值閃斷造成的連發）
static const int      kTouchDownPolls = 2;
static const uint32_t kTouchUpMs      = 150;
static void touch_poll() {
  static uint32_t lastPoll = 0, upSince = 0;
  static int downPolls = 0;
  static bool armed = true;
  uint32_t now = millis();
  if (now - lastPoll < 30) return;
  lastPoll = now;
  TouchData t;
  bool down = cstRead(t) && t.fingers == 1 && t.x < 240 && t.y < 240;
  if (down) {
    upSince = 0;
    if (++downPolls == kTouchDownPolls && armed) {
      armed = false;
      Con.printf("觸控 x=%u y=%u\n", t.x, t.y);
      post(EV_TOUCH);
    }
  } else {
    downPolls = 0;
    if (!upSince) upSince = now ? now : 1;
    if (!armed && now - upSince >= kTouchUpMs) armed = true;
  }
}

// 畫一幀：只更新「這幀或上一幀有東西」的列，切成帶狀緩衝用 DMA 送出（送的同時畫下一條）
static void draw_frame() {
  static uint32_t last = micros();
  static int prevLo = 0, prevHi = FACE_RH - 1;     // 上一幀畫過的列（要擦掉）；第一幀整塊更新
  uint32_t nowUs = micros();
  face.update((nowUs - last) * 1e-6f);
  last = nowUs;
  face.prepare();

  bool showVol = ovVolTimer.running(), showTime = ovTimeTimer.running();
  struct tm tmv = {};
  if (showTime) { time_t t = time(nullptr); localtime_r(&t, &tmv); }

  int lo = face.rowLo(), hi = face.rowHi();
  if (showVol)  { lo = min(lo, kOvVolY0);  hi = max(hi, kOvVolY1); }
  if (showTime) { lo = min(lo, kOvTimeY0); hi = max(hi, kOvTimeY1); }
  int curLo = lo, curHi = hi;
  if (prevLo <= prevHi) { lo = min(lo, prevLo); hi = max(hi, prevHi); }
  prevLo = curLo; prevHi = curHi;
  if (lo > hi) return;                              // 這幀和上一幀都全黑：不用傳

  lcdBeginRows(FACE_RX0, FACE_RY0 + lo, FACE_RW, hi - lo + 1);
  for (int y = lo; y <= hi; y += LCD_BAND_ROWS) {
    int rows = min(LCD_BAND_ROWS, hi + 1 - y);
    uint16_t *buf = lcdBandBuf();
    memset(buf, 0, (size_t)FACE_RW * rows * 2);
    face.raster(buf, y, rows);
    OvBand b = {buf, y, rows};
    if (showVol) ovVolume(b, volume);
    if (showTime) ovTime(b, clock_valid(), tmv.tm_hour, tmv.tm_min);
    lcdPushBand(rows);
  }
}

static void fps_report() {
  static uint32_t t0 = 0, frames = 0;
  frames++;
  uint32_t elapsed = millis() - t0;
  if (elapsed < 5000) return;
  Con.printf("fps %.1f\n", frames * 1000.0f / elapsed);
  t0 = millis(); frames = 0;
}

void setup() {
  Con.begin(115200);
  delay(300);
  Con.println("\nRobotFace start（? 看說明）");
  lcdInit();
  lcdFill(0x0000);
  Con.println(touchInit() ? "CST816S OK" : "WARNING: CST816S not responding");
  pinMode(PIN_BOOT, INPUT_PULLUP);

  face.begin();
  robot_init();          // 事件佇列要在 sr 任務啟動前建立
  if (!spkInit()) Con.println("WARNING: 喇叭初始化失敗");
  srInit();
  net_begin();
  robot_start();
}

void loop() {
  console_poll();
  button_poll();
  touch_poll();
  robot_tick();
  net_poll();
  ws_poll();
  draw_frame();
  fps_report();
  delay(1);              // 讓出 CPU 給核心1 的 idle 任務（task watchdog）
}
