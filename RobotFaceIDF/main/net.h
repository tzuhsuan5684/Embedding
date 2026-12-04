// net.h - WiFi + SNTP 校時。WiFi 目前只用來校時：校到或 20 秒連不上就整個關掉
// （無線電流尖峰會讓 USB 供電掉壓、螢幕重置）。F3 做 WebSocket 時這裡要改成常駐連線。
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "wifi_config.h"

static const uint32_t kNtpGiveUpMs = 20000;
static bool netOn = false;
static uint32_t netStart = 0;

static bool clock_valid() { return time(nullptr) > 1700000000; }

static void net_begin() {
  if (!(WIFI_ENABLE && WIFI_SSID[0])) {
    Serial.println("WiFi 未啟用或 wifi_config.h 沒填：現在幾點會顯示 --:--");
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);                           // 降低發射功率，減少瞬間電流
  configTzTime("CST-8", "pool.ntp.org", "time.google.com");     // 台灣 UTC+8
  netOn = true;
  netStart = millis();
  Serial.println("WiFi 連線中（時間由 SNTP 校正）");
}

static void net_poll() {
  if (!netOn) return;
  bool synced = clock_valid();
  if (!synced && millis() - netStart < kNtpGiveUpMs) return;
  netOn = false;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.println(synced ? "校時完成，WiFi 已關閉" : "WiFi 連不上，已關閉（時間顯示 --:--）");
}
