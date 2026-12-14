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
#include "prof.h"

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

// 觸控（每 30ms 輪詢）：手指放開時才判斷是「點一下」還是「上下滑」
//   * 讀值要合理：剛好 1 根手指、座標在螢幕內（雜訊常讀到 fingers=0xFF 或座標亂跳）
//   * 放開要持續 kTouchUpMs 才算真的放開（擋掉按著時讀值閃斷）
//   * 點一下：至少按著 kTouchDownPolls 次 → TOUCH；上下滑：垂直移動 >= kSwipeMinPx 且比水平移動多 → 音量 ±1
static const int      kTouchDownPolls = 2;
static const int      kSwipePolls     = 3;      // 滑動至少要讀到幾次（擋掉座標亂跳造成的假滑動）
static const int      kSwipeMinPx     = 50;
static const bool     kSwipeFlipY     = false;  // 實測上下相反就改成 true
static const uint32_t kTouchUpMs      = 150;
static void touch_poll() {
  static uint32_t lastPoll = 0, upSince = 0;
  static int downPolls = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  uint32_t now = millis();
  if (now - lastPoll < 30) return;
  lastPoll = now;
  TouchData t;
  bool down = cstRead(t) && t.fingers == 1 && t.x < 240 && t.y < 240;
  if (down) {
    if (downPolls == 0) { x0 = t.x; y0 = t.y; }
    x1 = t.x; y1 = t.y;
    downPolls++;
    upSince = 0;
    return;
  }
  if (downPolls == 0) return;
  if (!upSince) upSince = now ? now : 1;
  if (now - upSince < kTouchUpMs) return;     // 還沒確定放開

  int dx = x1 - x0, dy = (y1 - y0) * (kSwipeFlipY ? -1 : 1);
  if (downPolls >= kSwipePolls && abs(dy) >= kSwipeMinPx && abs(dy) > abs(dx) * 3 / 2) {
    Con.printf("觸控 %s滑（dy=%d）\n", dy < 0 ? "上" : "下", dy);
    post(dy < 0 ? EV_VOL_UP : EV_VOL_DOWN);
  } else if (downPolls >= kTouchDownPolls) {
    Con.printf("觸控 x=%d y=%d\n", x0, y0);
    post(EV_TOUCH);
  }
  downPolls = 0;
}

// ───────── 螢幕外圈狀態光環（顏色 = robot.h 的 ringRGB）─────────
// 臉框外的部分（上下左右四塊）只在顏色變的時候畫一次；臉框內的部分每次重畫那幾列時一起補上。
static const float kRingOut = 119.0f, kRingIn = 114.0f;

static inline float ring_cover(int x, int y) {          // 這個像素被光環蓋住多少（0~1，邊緣反鋸齒）
  float dx = x + 0.5f - 120, dy = y + 0.5f - 120, d = sqrtf(dx * dx + dy * dy);
  float a = fminf(d - kRingIn, kRingOut - d) + 0.5f;
  return a <= 0 ? 0 : (a >= 1 ? 1 : a);
}
// 光環顏色；計時中（ringFrac < 1）從 12 點鐘方向順時針算，超過剩餘比例的部分畫成暗色
static inline uint16_t ring_px(float a, int x, int y) {
  if (ringFrac < 1.0f) {
    float th = atan2f(x + 0.5f - 120, 120 - (y + 0.5f)) * (0.5f / 3.14159265f);   // -0.5..0.5，12 點 = 0
    if (th < 0) th += 1;
    if (th > ringFrac) a *= 0.15f;
  }
  return ovColor((uint8_t)(ringRGB[0] * a), (uint8_t)(ringRGB[1] * a), (uint8_t)(ringRGB[2] * a));
}

// 畫一塊臉框外的矩形區域（整塊重畫，背景黑）
static void ring_region(int x, int y, int w, int h) {
  const int perBand = LCD_BAND_W * LCD_BAND_ROWS / w;   // 每塊緩衝放得下幾列
  lcdBeginRows(x, y, w, h);
  for (int r = 0; r < h; r += perBand) {
    int rows = min(perBand, h - r);
    uint16_t *buf = lcdBandBuf();
    for (int j = 0; j < rows; j++)
      for (int i = 0; i < w; i++) {
        float a = ring_cover(x + i, y + r + j);
        buf[j * w + i] = a > 0 ? ring_px(a, x + i, y + r + j) : 0;
      }
    lcdPushBand(rows, w);
  }
}

static void ring_outside() {
  ring_region(0, 0, 240, FACE_RY0);                                         // 上
  ring_region(0, FACE_RY0 + FACE_RH, 240, 240 - FACE_RY0 - FACE_RH);        // 下
  ring_region(0, FACE_RY0, FACE_RX0, FACE_RH);                              // 左
  ring_region(FACE_RX0 + FACE_RW, FACE_RY0, 240 - FACE_RX0 - FACE_RW, FACE_RH);   // 右
}

// 臉框內的光環：補進帶狀緩衝（只畫在黑色的地方，不蓋到眼睛）
static void ring_band(uint16_t *buf, int by0, int rows) {
  for (int j = 0; j < rows; j++) {
    int sy = FACE_RY0 + by0 + j;
    float yy = sy + 0.5f - 120;
    if (fabsf(yy) > kRingOut + 1) continue;
    float ro = kRingOut + 1, ri = kRingIn - 1;
    int xo = (int)sqrtf(ro * ro - yy * yy) + 1;
    int xi = fabsf(yy) < ri ? (int)sqrtf(ri * ri - yy * yy) : 0;
    uint16_t *row = buf + j * FACE_RW;
    for (int side = -1; side <= 1; side += 2) {
      int a0 = side < 0 ? 120 - xo : 120 + xi, a1 = side < 0 ? 120 - xi : 120 + xo;
      for (int sx = max(a0, FACE_RX0); sx <= min(a1, FACE_RX0 + FACE_RW - 1); sx++) {
        uint16_t &px = row[sx - FACE_RX0];
        if (px) continue;
        float a = ring_cover(sx, sy);
        if (a > 0) px = ring_px(a, sx, sy);
      }
    }
  }
}

// 畫一幀：只更新「這幀或上一幀有東西」的列，切成帶狀緩衝用 DMA 送出（送的同時畫下一條）
static void draw_frame() {
  static uint32_t last = micros();
  static int prevLo = 0, prevHi = FACE_RH - 1;     // 上一幀畫過的列（要擦掉）；第一幀整塊更新
  static uint8_t lastRing[3] = {1, 2, 3};          // 不可能的值：第一幀一定會畫光環
  static int lastFrac = -1;
  int frac = (int)(ringFrac * 180);                 // 計時倒數：每縮短 2 度重畫一次
  bool ringChanged = memcmp(lastRing, ringRGB, 3) != 0 || frac != lastFrac;
  if (ringChanged) {                                // 光環換色：臉框外重畫，臉框內整塊重畫一次
    memcpy(lastRing, ringRGB, 3);
    lastFrac = frac;
    ring_outside();
    prevLo = 0; prevHi = FACE_RH - 1;
  }
  int64_t tf = prof_now(), tu = tf;
  uint32_t nowUs = micros();
  face.update((nowUs - last) * 1e-6f);
  last = nowUs;
  face.prepare();
  prof_add(profUpdate, tu);
  if (profLipUntil && tf < profLipUntil)
    Con.printf("lip,%lu,%.3f,%.3f\n", (unsigned long)millis(), spk_level(), face.mouthOpen());

  bool showVol = ovVolTimer.running(), showTime = ovTimeTimer.running();
  bool showLeft = !showTime && ovTimerTimer.running();   // 計時剩餘 MM:SS（和時間顯示同位置）
  uint32_t left = (timer_left_ms() + 999) / 1000;
  struct tm tmv = {};
  if (showTime) { time_t t = time(nullptr); localtime_r(&t, &tmv); }

  int lo = face.rowLo(), hi = face.rowHi();
  if (showVol)  { lo = min(lo, kOvVolY0);  hi = max(hi, kOvVolY1); }
  if (showTime || showLeft) { lo = min(lo, kOvTimeY0); hi = max(hi, kOvTimeY1); }
  int curLo = lo, curHi = hi;
  if (prevLo <= prevHi) { lo = min(lo, prevLo); hi = max(hi, prevHi); }
  prevLo = curLo; prevHi = curHi;
  if (lo > hi) { prof_add(profFrame, tf); prof_add_us(profRows, 0); return; }   // 這幀和上一幀都全黑：不用傳

  uint64_t uRaster = 0, uRing = 0, uOv = 0, uWait = 0;
  int64_t t = prof_now();
  lcdBeginRows(FACE_RX0, FACE_RY0 + lo, FACE_RW, hi - lo + 1);
  uWait += prof_now() - t;
  for (int y = lo; y <= hi; y += LCD_BAND_ROWS) {
    int rows = min(LCD_BAND_ROWS, hi + 1 - y);
    t = prof_now();
    uint16_t *buf = lcdBandBuf();
    int64_t t1 = prof_now(); uWait += t1 - t;
    memset(buf, 0, (size_t)FACE_RW * rows * 2);
    face.raster(buf, y, rows);
    int64_t t2 = prof_now(); uRaster += t2 - t1;
    ring_band(buf, y, rows);
    int64_t t3 = prof_now(); uRing += t3 - t2;
    OvBand b = {buf, y, rows};
    if (showVol) ovVolume(b, volume);
    if (showTime) ovTime(b, clock_valid(), tmv.tm_hour, tmv.tm_min);
    if (showLeft) ovTime(b, true, min(left / 60, 99UL), left % 60);
    uOv += prof_now() - t3;
    lcdPushBand(rows);
  }
  prof_add_us(profRaster, uRaster); prof_add_us(profRing, uRing);
  prof_add_us(profOverlay, uOv); prof_add_us(profWait, uWait);
  prof_add_us(profRows, hi - lo + 1);
  prof_add(profFrame, tf);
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
  if (!screenOff) { draw_frame(); fps_report(); }   // 關螢幕時不畫，省 CPU 和 SPI
  delay(1);              // 讓出 CPU 給核心1 的 idle 任務（task watchdog）
}
