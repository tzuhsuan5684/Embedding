// RobotFace - 桌面語音機器人
// Board: ESP32-S3-DevKitC-1 (N16R8)，ESP-IDF + arduino-esp32 + esp-sr。
//
// 已完成：F1 喚醒詞 + BOOT 鍵、F2 本機中文指令、F4 表情與觸控、F6 狀態燈、GRAFCET 狀態機、WiFi 狀態。
// 未完成：F3 WebSocket 問答（錄音、上傳、TTS 串流）、字幕 → 先用序列埠鍵盤「模擬事件」（見 console.h）；
// 之後各模組做好，只要改成呼叫 post(EV_xxx) 即可，狀態機本身不用動。
//
//   robot.h    狀態機、本機指令、摸頭（表情觸發總表在這裡）
//   speaker.h  喇叭播放（提示音、PCM 串流）
//   sr.h       麥克風 + MultiNet 自訂喚醒詞與指令辨識（喚醒詞在這裡改）
//   net.h      WiFi 連線狀態、SNTP 校時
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

#define PIN_BOOT 0       // 板載 BOOT 鍵（開機後當一般按鍵，按下 = LOW）

static uint16_t *fb;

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

// 觸控（每 30ms 輪詢）：按下瞬間送 TOUCH 事件
static void touch_poll() {
  static uint32_t lastPoll = 0;
  static bool wasDown = false;
  if (millis() - lastPoll < 30) return;
  lastPoll = millis();
  TouchData t;
  if (!cstRead(t)) return;
  bool down = t.fingers > 0;
  if (down && !wasDown) post(EV_TOUCH);
  wasDown = down;
}

static void draw_frame() {
  static uint32_t last = micros();
  uint32_t nowUs = micros();
  face.update((nowUs - last) * 1e-6f);
  last = nowUs;

  face.render();
  if (ovVolTimer.running()) ovVolume(fb, volume);
  if (ovTimeTimer.running()) {
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    ovTime(fb, clock_valid(), tmv.tm_hour, tmv.tm_min);
  }
  lcdPush(FACE_RX0, FACE_RY0, FACE_RW, FACE_RH, fb);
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

  fb = (uint16_t *)malloc((size_t)FACE_RW * FACE_RH * 2);
  if (!fb) { Con.println("framebuffer alloc failed"); while (1) delay(1000); }
  face.begin(fb);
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
  draw_frame();
  fps_report();
  delay(1);              // 讓出 CPU 給核心1 的 idle 任務（task watchdog）
}
