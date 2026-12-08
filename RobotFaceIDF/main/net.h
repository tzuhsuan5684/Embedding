// net.h - WiFi 連線狀態 → wifiOk 與 EV_WIFI_UP / EV_WIFI_DOWN；連上時順便 SNTP 校時。
//
// 三種模式（由 wifi_config.h 決定）：
//   常駐（預設）  WIFI_ENABLE=1 且有 SSID：一直連著，斷線/恢復送事件。n 鍵 = 手動斷線/重連（測離線）。
//   只校時        另外 #define WIFI_KEEP_ON 0：校到時間或 20 秒連不上就關 WiFi（USB 供電不穩時用），
//                 網路通/斷改由 n 鍵模擬。
//   模擬          WIFI_ENABLE=0 或沒填 SSID：不開 WiFi，網路通/斷由 n 鍵模擬。
// 常駐模式且有設 SERVER_URL 時，「網路正常」= WiFi 連上 且 WebSocket 連上筆電（F5 離線降級的判斷）。
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "wifi_config.h"
#include "dualserial.h"
#include "robot.h"
#include "ws.h"

#ifndef WIFI_KEEP_ON
#define WIFI_KEEP_ON 1
#endif

static const uint32_t kNtpGiveUpMs   = 20000;  // 只校時模式：多久連不上就放棄
static const uint32_t kBootGraceMs   = 15000;  // 常駐模式：開機後多久還沒連上才算離線（避免開機閃離線臉）
static const uint32_t kDownDebounceMs = 3000;  // 常駐模式：斷線持續多久才算離線（避免短暫斷線）

enum NetMode { NET_SIM, NET_TIME_ONLY, NET_LIVE };
static NetMode netMode = NET_SIM;
static bool netRadioOn = false;        // WiFi 無線電是否開著
static bool netManualOff = false;      // n 鍵手動斷線中
static bool netRawUp = false;          // WiFi.status() 目前是否已連線
static uint32_t netStart = 0, netRawChangeAt = 0;

static bool clock_valid() { return time(nullptr) > 1700000000; }

static void net_set_ok(bool ok) {
  if (ok == wifiOk) return;
  wifiOk = ok;
  Con.printf("網路 %s\n", ok ? "恢復" : "中斷");
  post(ok ? EV_WIFI_UP : EV_WIFI_DOWN);
}

static void net_begin() {
  if (!(WIFI_ENABLE && WIFI_SSID[0])) {
    Con.println("WiFi 未啟用或 wifi_config.h 沒填：網路由 n 鍵模擬，現在幾點顯示 --:--");
    return;
  }
  netMode = WIFI_KEEP_ON ? NET_LIVE : NET_TIME_ONLY;
  // 除錯：印出斷線原因（同一原因 5 秒內只印一次）與拿到的 IP
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
    static uint8_t lastReason = 0;
    static uint32_t lastAt = 0;
    uint8_t r = info.wifi_sta_disconnected.reason;
    if (r != lastReason || millis() - lastAt > 5000) {
      Con.printf("WiFi 斷線，原因 %u（%s）\n", r, WiFi.disconnectReasonName((wifi_err_reason_t)r));
      lastReason = r;
      lastAt = millis();
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) {
    Con.printf("WiFi 取得 IP %s\n", WiFi.localIP().toString().c_str());
  }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);                           // 降低發射功率，減少瞬間電流（USB 供電掉壓會讓螢幕重置）
  configTzTime("CST-8", "pool.ntp.org", "time.google.com");     // 台灣 UTC+8；之後每次連上都會自動校時
  netRadioOn = true;
  netStart = netRawChangeAt = millis();
  Con.println(netMode == NET_LIVE ? "WiFi 連線中（常駐）" : "WiFi 連線中（只校時，完成後關閉）");
  if (netMode == NET_LIVE) ws_begin();                          // 筆電伺服器（連不上會自己重試）
}

static void net_poll() {
  if (!netRadioOn) return;
  uint32_t now = millis();

  if (netMode == NET_TIME_ONLY) {
    bool synced = clock_valid();
    if (!synced && now - netStart < kNtpGiveUpMs) return;
    netRadioOn = false;
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    Con.println(synced ? "校時完成，WiFi 已關閉" : "WiFi 連不上，已關閉（時間顯示 --:--）");
    return;
  }

  // NET_LIVE：連上立刻算恢復；斷線要持續一段時間才算中斷
  bool up = WiFi.status() == WL_CONNECTED && (!ws_enabled() || ws_connected());
  if (up != netRawUp) { netRawUp = up; netRawChangeAt = now; }
  if (up) net_set_ok(true);
  else if (now - netRawChangeAt >= kDownDebounceMs && now - netStart >= kBootGraceMs) net_set_ok(false);
}

// n 鍵：常駐模式 = 真的斷線/重連；其他模式 = 直接切換模擬的網路狀態
static void net_toggle() {
  if (netMode != NET_LIVE) {
    net_set_ok(!wifiOk);
    return;
  }
  netManualOff = !netManualOff;
  Con.printf("手動%s WiFi\n", netManualOff ? "斷開" : "重連");
  if (netManualOff) WiFi.disconnect();
  else WiFi.begin(WIFI_SSID, WIFI_PASS);
}
