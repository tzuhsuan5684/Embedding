// dualserial.h - 程式用的序列埠 Con：同時走開發板的兩個 USB 孔
//   「UART」孔 → UART0（Serial0）
//   「USB」孔  → 晶片內建 USB-Serial-JTAG（系統 log 也在這裡，見 sdkconfig 的 CONSOLE 設定）
// 輸出兩邊都送；輸入兩邊都收。接哪一個孔都能看到訊息、用鍵盤模擬事件。
#pragma once
#include <Arduino.h>
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

class DualSerial : public Stream {
public:
  void begin(unsigned long baud) {
    Serial0.begin(baud);
    if (!usb_serial_jtag_is_driver_installed()) {
      usb_serial_jtag_driver_config_t cfg = {};
      cfg.tx_buffer_size = 1024;
      cfg.rx_buffer_size = 256;
      if (usb_serial_jtag_driver_install(&cfg) != ESP_OK) return;
    }
    usb_serial_jtag_vfs_use_driver();      // 系統 log 也改走 driver，避免和這裡的輸出互相打斷
    usbOk_ = true;
  }

  int available() override { return peek() >= 0; }
  int peek() override {
    if (peek_ < 0) {
      uint8_t c;
      if (Serial0.available()) peek_ = Serial0.read();
      else if (usbOk_ && usb_serial_jtag_read_bytes(&c, 1, 0) == 1) peek_ = c;
    }
    return peek_;
  }
  int read() override { int c = peek(); peek_ = -1; return c; }

  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *buf, size_t n) override {
    Serial0.write(buf, n);
    if (usbOk_ && usb_serial_jtag_is_connected()) usb_serial_jtag_write_bytes(buf, n, 0);   // 沒接電腦就不等
    return n;
  }
  using Print::write;

private:
  bool usbOk_ = false;
  int peek_ = -1;
};

static DualSerial Con;
