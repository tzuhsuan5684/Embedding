// lcd.h - GC9A01 螢幕 + CST816S 觸控驅動（沿用 RoundLCDTest 已驗證的初始化：BGR、反色開、觸控 X 鏡像）
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>

#define PIN_SCLK 12
#define PIN_MOSI 11
#define PIN_CS   10
#define PIN_DC    9
#define PIN_RST  14
#define PIN_BL   21
#define PIN_TP_SDA 1
#define PIN_TP_SCL 2
#define PIN_TP_INT 7
#define PIN_TP_RST 8
#define CST816_ADDR 0x15

static SPIClass &spi = SPI;
static const SPISettings spiCfg(40000000, MSBFIRST, SPI_MODE0);

static inline void csLow()  { digitalWrite(PIN_CS, LOW); }
static inline void csHigh() { digitalWrite(PIN_CS, HIGH); }

static void lcdCmd(uint8_t c) { digitalWrite(PIN_DC, LOW); csLow(); spi.transfer(c); csHigh(); }
static void lcdData(uint8_t d) { digitalWrite(PIN_DC, HIGH); csLow(); spi.transfer(d); csHigh(); }
static void lcdCmdData(uint8_t c, std::initializer_list<uint8_t> d) { lcdCmd(c); for (uint8_t v : d) lcdData(v); }

static void lcdInit() {
  pinMode(PIN_CS, OUTPUT); pinMode(PIN_DC, OUTPUT);
  pinMode(PIN_RST, OUTPUT); pinMode(PIN_BL, OUTPUT);
  csHigh();
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW);  delay(20);
  digitalWrite(PIN_RST, HIGH); delay(120);

  spi.begin(PIN_SCLK, -1, PIN_MOSI, PIN_CS);
  spi.beginTransaction(spiCfg);

  lcdCmd(0xEF);
  lcdCmdData(0xEB, {0x14});
  lcdCmd(0xFE); lcdCmd(0xEF);
  lcdCmdData(0xEB, {0x14});
  lcdCmdData(0x84, {0x40}); lcdCmdData(0x85, {0xFF}); lcdCmdData(0x86, {0xFF});
  lcdCmdData(0x87, {0xFF}); lcdCmdData(0x88, {0x0A}); lcdCmdData(0x89, {0x21});
  lcdCmdData(0x8A, {0x00}); lcdCmdData(0x8B, {0x80}); lcdCmdData(0x8C, {0x01});
  lcdCmdData(0x8D, {0x01}); lcdCmdData(0x8E, {0xFF}); lcdCmdData(0x8F, {0xFF});
  lcdCmdData(0xB6, {0x00, 0x00});
  lcdCmdData(0x36, {0x48});           // BGR + MX（水平翻轉：這片螢幕的安裝方向 X 是反的）
  lcdCmdData(0x3A, {0x05});
  lcdCmdData(0x90, {0x08, 0x08, 0x08, 0x08});
  lcdCmdData(0xBD, {0x06}); lcdCmdData(0xBC, {0x00});
  lcdCmdData(0xFF, {0x60, 0x01, 0x04});
  lcdCmdData(0xC3, {0x13}); lcdCmdData(0xC4, {0x13}); lcdCmdData(0xC9, {0x22});
  lcdCmdData(0xBE, {0x11}); lcdCmdData(0xE1, {0x10, 0x0E});
  lcdCmdData(0xDF, {0x21, 0x0c, 0x02});
  lcdCmdData(0xF0, {0x45, 0x09, 0x08, 0x08, 0x26, 0x2A});
  lcdCmdData(0xF1, {0x43, 0x70, 0x72, 0x36, 0x37, 0x6F});
  lcdCmdData(0xF2, {0x45, 0x09, 0x08, 0x08, 0x26, 0x2A});
  lcdCmdData(0xF3, {0x43, 0x70, 0x72, 0x36, 0x37, 0x6F});
  lcdCmdData(0xED, {0x1B, 0x0B}); lcdCmdData(0xAE, {0x77}); lcdCmdData(0xCD, {0x63});
  lcdCmdData(0x70, {0x07, 0x07, 0x04, 0x0E, 0x0F, 0x09, 0x07, 0x08, 0x03});
  lcdCmdData(0xE8, {0x34});
  lcdCmdData(0x62, {0x18, 0x0D, 0x71, 0xED, 0x70, 0x70, 0x18, 0x0F, 0x71, 0xEF, 0x70, 0x70});
  lcdCmdData(0x63, {0x18, 0x11, 0x71, 0xF1, 0x70, 0x70, 0x18, 0x13, 0x71, 0xF3, 0x70, 0x70});
  lcdCmdData(0x64, {0x28, 0x29, 0xF1, 0x01, 0xF1, 0x00, 0x07});
  lcdCmdData(0x66, {0x3C, 0x00, 0xCD, 0x67, 0x45, 0x45, 0x10, 0x00, 0x00, 0x00});
  lcdCmdData(0x67, {0x00, 0x3C, 0x00, 0x00, 0x00, 0x01, 0x54, 0x10, 0x32, 0x98});
  lcdCmdData(0x74, {0x10, 0x85, 0x80, 0x00, 0x00, 0x4E, 0x00});
  lcdCmdData(0x98, {0x3e, 0x07});
  lcdCmd(0x35);
  lcdCmd(0x21);                       // 此面板需要反色
  lcdCmd(0x11); delay(120);
  lcdCmd(0x29); delay(20);
  digitalWrite(PIN_BL, HIGH);
}

static void lcdSetWindow(int x0, int y0, int x1, int y1) {
  lcdCmdData(0x2A, {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1});
  lcdCmdData(0x2B, {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1});
  lcdCmd(0x2C);
}

// 推一塊 RGB565（高位元組在前）到螢幕
static void lcdPush(int x, int y, int w, int h, const uint16_t *px) {
  lcdSetWindow(x, y, x + w - 1, y + h - 1);
  digitalWrite(PIN_DC, HIGH);
  csLow();
  const uint8_t *p = (const uint8_t *)px;
  uint32_t total = (uint32_t)w * h * 2;
  while (total) {
    uint32_t n = total > 4096 ? 4096 : total;
    spi.writeBytes(p, n);
    p += n; total -= n;
  }
  csHigh();
}

static void lcdFill(uint16_t c) {
  static uint16_t line[240];
  uint16_t s = (c >> 8) | (c << 8);
  for (int i = 0; i < 240; i++) line[i] = s;
  lcdSetWindow(0, 0, 239, 239);
  digitalWrite(PIN_DC, HIGH);
  csLow();
  for (int y = 0; y < 240; y++) spi.writeBytes((const uint8_t *)line, 480);
  csHigh();
}

// ---------- 觸控 ----------
struct TouchData { uint8_t gesture; uint8_t fingers; uint16_t x, y; };

static bool cstRead(TouchData &t) {
  Wire.beginTransmission(CST816_ADDR);
  Wire.write(0x01);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)CST816_ADDR, 6) != 6) return false;
  t.gesture = Wire.read();
  t.fingers = Wire.read();
  uint8_t xh = Wire.read(), xl = Wire.read(), yh = Wire.read(), yl = Wire.read();
  t.x = ((xh & 0x0F) << 8) | xl;
  t.y = ((yh & 0x0F) << 8) | yl;
  return true;
}

static bool touchInit() {
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);  delay(10);
  digitalWrite(PIN_TP_RST, HIGH); delay(60);
  Wire.begin(PIN_TP_SDA, PIN_TP_SCL, 400000);
  pinMode(PIN_TP_INT, INPUT_PULLUP);
  Wire.beginTransmission(CST816_ADDR); Wire.write(0xFE); Wire.write(0x01); Wire.endTransmission();  // 關自動休眠
  TouchData t;
  return cstRead(t);
}
