// overlay.h - 疊在表情上的小顯示：時間 HH:MM、音量條。畫進帶狀緩衝（RGB565, byte-swapped）。
// 座標都是臉框內的座標；帶狀緩衝 fb 對應臉框第 by0 ~ by0+rows-1 列。
#pragma once
#include <stdint.h>
#include <time.h>
#include "face.h"

// 5x7 點陣字：0~9、':'、'-'（每列低 5 bit，bit4 = 最左）
static const uint8_t kGlyph[12][7] = {
  {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
  {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
  {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
  {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
  {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
  {0x00,0x04,0x00,0x00,0x00,0x04,0x00},  // ':'
  {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},  // '-'
};

static inline uint16_t ovColor(uint8_t r, uint8_t g, uint8_t b) {
  uint16_t v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
  return (v >> 8) | (v << 8);                       // 與 face.h 一樣先 byte-swap 給 SPI
}

struct OvBand { uint16_t *fb; int y0, rows; };

static void ovRect(const OvBand &b, int x, int y, int w, int h, uint16_t c) {
  int j0 = y > b.y0 ? y : b.y0, j1 = y + h < b.y0 + b.rows ? y + h : b.y0 + b.rows;
  int i0 = x > 0 ? x : 0, i1 = x + w < FACE_RW ? x + w : FACE_RW;
  for (int j = j0; j < j1; j++) {
    uint16_t *row = b.fb + (j - b.y0) * FACE_RW;
    for (int i = i0; i < i1; i++) row[i] = c;
  }
}

static void ovGlyph(const OvBand &fb, int g, int x, int y, int s, uint16_t c) {
  for (int r = 0; r < 7; r++)
    for (int col = 0; col < 5; col++)
      if (kGlyph[g][r] & (0x10 >> col)) ovRect(fb, x + col * s, y + r * s, s, s, c);
}

// 這兩個疊圖佔用的列（臉框座標），給「只更新有變動的列」用
static const int kOvTimeY0 = 118, kOvTimeY1 = 118 + 7 * 5 - 1;
static const int kOvVolY0 = 128, kOvVolY1 = 128 + 16 - 1;

// 畫 "HH:MM"（置中於臉框下半部）。valid=false 時畫 "--:--"
static void ovTime(const OvBand &fb, bool valid, int hh, int mm) {
  const int s = 5, cw = 6 * s;                      // 每字 5 欄 + 1 欄間距
  int idx[5] = {valid ? hh / 10 : 11, valid ? hh % 10 : 11, 10, valid ? mm / 10 : 11, valid ? mm % 10 : 11};
  int x0 = (FACE_RW - (5 * cw - s)) / 2, y0 = kOvTimeY0;
  uint16_t c = ovColor(255, 255, 255);
  for (int i = 0; i < 5; i++) ovGlyph(fb, idx[i], x0 + i * cw, y0, s, c);
}

// 畫音量條（0~10 格）
static void ovVolume(const OvBand &fb, int vol) {
  const int n = 10, w = 12, gap = 4, h = 16;
  int x0 = (FACE_RW - (n * w + (n - 1) * gap)) / 2, y0 = kOvVolY0;
  uint16_t on = ovColor(80, 220, 120), off = ovColor(50, 50, 60);
  for (int i = 0; i < n; i++) ovRect(fb, x0 + i * (w + gap), y0, w, h, i < vol ? on : off);
}
