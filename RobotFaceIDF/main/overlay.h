// overlay.h - 疊在表情上的小顯示：時間 HH:MM、音量條。直接畫進表情的 framebuffer（RGB565, byte-swapped）。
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

static void ovRect(uint16_t *fb, int x, int y, int w, int h, uint16_t c) {
  for (int j = y; j < y + h; j++) {
    if (j < 0 || j >= FACE_RH) continue;
    for (int i = x; i < x + w; i++) if (i >= 0 && i < FACE_RW) fb[j * FACE_RW + i] = c;
  }
}

static void ovGlyph(uint16_t *fb, int g, int x, int y, int s, uint16_t c) {
  for (int r = 0; r < 7; r++)
    for (int col = 0; col < 5; col++)
      if (kGlyph[g][r] & (0x10 >> col)) ovRect(fb, x + col * s, y + r * s, s, s, c);
}

// 畫 "HH:MM"（置中於 framebuffer 下半部）。valid=false 時畫 "--:--"
static void ovTime(uint16_t *fb, bool valid, int hh, int mm) {
  const int s = 5, cw = 6 * s;                      // 每字 5 欄 + 1 欄間距
  int idx[5] = {valid ? hh / 10 : 11, valid ? hh % 10 : 11, 10, valid ? mm / 10 : 11, valid ? mm % 10 : 11};
  int x0 = (FACE_RW - (5 * cw - s)) / 2, y0 = 118;
  uint16_t c = ovColor(255, 255, 255);
  for (int i = 0; i < 5; i++) ovGlyph(fb, idx[i], x0 + i * cw, y0, s, c);
}

// 畫音量條（0~10 格）
static void ovVolume(uint16_t *fb, int vol) {
  const int n = 10, w = 12, gap = 4, h = 16;
  int x0 = (FACE_RW - (n * w + (n - 1) * gap)) / 2, y0 = 128;
  uint16_t on = ovColor(80, 220, 120), off = ovColor(50, 50, 60);
  for (int i = 0; i < n; i++) ovRect(fb, x0 + i * (w + gap), y0, w, h, i < vol ? on : off);
}
