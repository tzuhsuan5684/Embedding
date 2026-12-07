// wifi_config.example.h - 範本。複製成 wifi_config.h 再填入（wifi_config.h 已列在 .gitignore，不會被提交）。
#pragma once
#define WIFI_SSID ""
#define WIFI_PASS ""

// 1 = 開機時連 WiFi；0 = 完全不啟動 WiFi（排查黑屏用）
#define WIFI_ENABLE 1

// 筆電伺服器（server/server.py 啟動時會印出這行）；留空 = 問答用鍵盤模擬
#define SERVER_URL ""

// 0 = 校完時間就關 WiFi（USB 供電不穩、螢幕會重置時用；問答功能會停用）
// #define WIFI_KEEP_ON 0
