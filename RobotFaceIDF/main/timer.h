// timer.h - 非阻塞一次性計時器。用「經過時間」比較，millis() 溢位也正確。
#pragma once
#include <Arduino.h>

struct OneShot {
  uint32_t t0 = 0, dur = 0;
  bool on = false;
  void start(uint32_t ms) { t0 = millis(); dur = ms; on = true; }
  void stop() { on = false; }
  // 到期的那一次回傳 true，之後回傳 false
  bool expired() {
    if (!on || millis() - t0 < dur) return false;
    on = false;
    return true;
  }
  // 尚未到期
  bool running() { expired(); return on; }
};
