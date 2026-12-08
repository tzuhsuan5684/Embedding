// lcd.h - GC9A01 螢幕 + CST816S 觸控驅動（沿用 RoundLCDTest 已驗證的初始化：BGR、反色開、觸控 X 鏡像）
//
// 螢幕走 ESP-IDF spi_master + DMA：畫面切成一條條「帶狀」(band)，兩塊內部 RAM 緩衝輪流用，
// 一塊在 DMA 傳輸時 CPU 同時畫下一塊，傳輸和繪圖重疊。
//   lcdBeginRows(x, y0, w, h)  設定這一幀要更新的區域（會先等上一幀傳完）
//   lcdBandBuf()               取得一塊可以寫的帶狀緩衝（LCD_BAND_ROWS 列 x LCD_BAND_W 欄）
//   lcdPushBand(h)             把剛寫好的 h 列丟給 DMA（不等傳完）
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "dualserial.h"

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

// SPI 時脈。10/11/12 腳是 FSPI 的 IOMUX 腳位，可以跑 80 MHz；畫面出現雜點/花屏就改回 40000000
#ifndef LCD_SPI_HZ
#define LCD_SPI_HZ 80000000
#endif
#define LCD_BAND_W    208          // 帶狀緩衝寬度（= FACE_RW）
#define LCD_BAND_ROWS 16           // 每塊帶狀緩衝的列數

static spi_device_handle_t lcdDev;
static uint16_t *lcdBuf[2];
static spi_transaction_t lcdTrans[2];
static int lcdInFlight = 0, lcdNext = 0;

// 每筆傳輸開始前由 SPI 中斷呼叫：設定 D/C 腳（user = 0 指令 / 1 資料）
static void IRAM_ATTR lcdPreCb(spi_transaction_t *t) { gpio_set_level((gpio_num_t)PIN_DC, (int)(intptr_t)t->user); }

static void lcdWaitAll() {
  while (lcdInFlight) {
    spi_transaction_t *r;
    spi_device_get_trans_result(lcdDev, &r, portMAX_DELAY);
    lcdInFlight--;
  }
}

static void lcdXfer(bool data, const uint8_t *p, int n) {
  if (!n) return;
  spi_transaction_t t = {};
  t.length = n * 8;
  t.user = (void *)(intptr_t)data;
  if (n <= 4) { t.flags = SPI_TRANS_USE_TXDATA; memcpy(t.tx_data, p, n); }
  else t.tx_buffer = p;
  spi_device_polling_transmit(lcdDev, &t);
}
static void lcdCmd(uint8_t c) { lcdXfer(false, &c, 1); }
static void lcdCmdData(uint8_t c, std::initializer_list<uint8_t> d) {
  lcdCmd(c);
  uint8_t b[16]; int n = 0;
  for (uint8_t v : d) b[n++] = v;
  lcdXfer(true, b, n);
}

static void lcdInit() {
  pinMode(PIN_DC, OUTPUT); pinMode(PIN_RST, OUTPUT); pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW);  delay(20);
  digitalWrite(PIN_RST, HIGH); delay(120);

  const size_t bandBytes = (size_t)LCD_BAND_W * LCD_BAND_ROWS * 2;
  spi_bus_config_t bus = {};
  bus.mosi_io_num = PIN_MOSI; bus.miso_io_num = -1; bus.sclk_io_num = PIN_SCLK;
  bus.quadwp_io_num = -1; bus.quadhd_io_num = -1;
  bus.max_transfer_sz = bandBytes;
  ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
  spi_device_interface_config_t dev = {};
  dev.clock_speed_hz = LCD_SPI_HZ;
  dev.mode = 0;
  dev.spics_io_num = PIN_CS;
  dev.queue_size = 2;
  dev.pre_cb = lcdPreCb;
  ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &lcdDev));
  for (int i = 0; i < 2; i++) {
    lcdBuf[i] = (uint16_t *)heap_caps_malloc(bandBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!lcdBuf[i]) { Con.println("LCD band buffer alloc failed"); while (1) delay(1000); }
  }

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

// 背光開關（關掉時螢幕內容還在，打開就恢復原畫面）
static void lcdBacklight(bool on) { digitalWrite(PIN_BL, on ? HIGH : LOW); }

static void lcdSetWindow(int x0, int y0, int x1, int y1) {
  lcdWaitAll();                       // 輪詢式傳輸前，排隊中的 DMA 要先做完
  lcdCmdData(0x2A, {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1});
  lcdCmdData(0x2B, {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1});
  lcdCmd(0x2C);
}

// 這一幀要更新的區域：寬 w（<= LCD_BAND_W）、從 y0 開始 h 列；之後依序 lcdBandBuf / lcdPushBand
static void lcdBeginRows(int x, int y0, int w, int h) { lcdSetWindow(x, y0, x + w - 1, y0 + h - 1); }

static uint16_t *lcdBandBuf() {
  if (lcdInFlight == 2) {             // 兩塊都在傳：等最舊的那塊（就是 lcdNext）傳完
    spi_transaction_t *r;
    spi_device_get_trans_result(lcdDev, &r, portMAX_DELAY);
    lcdInFlight--;
  }
  return lcdBuf[lcdNext];
}

static void lcdPushBand(int rows, int w = LCD_BAND_W) {
  spi_transaction_t &t = lcdTrans[lcdNext];
  t = {};
  t.length = (size_t)w * rows * 16;
  t.tx_buffer = lcdBuf[lcdNext];
  t.user = (void *)1;
  spi_device_queue_trans(lcdDev, &t, portMAX_DELAY);
  lcdInFlight++;
  lcdNext ^= 1;
}

static void lcdFill(uint16_t c) {
  uint16_t s = (c >> 8) | (c << 8);
  lcdBeginRows(0, 0, 240, 240);
  const int rows = LCD_BAND_W * LCD_BAND_ROWS / 240;   // 每塊緩衝可放幾列 240 寬的像素
  for (int y = 0; y < 240; y += rows) {
    uint16_t *b = lcdBandBuf();
    for (int i = 0; i < 240 * rows; i++) b[i] = s;
    lcdPushBand(min(rows, 240 - y), 240);
  }
  lcdWaitAll();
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
