// wifi_config.example.h - 範本。複製成 wifi_config.h 再填入 WiFi，才能用 SNTP 校時（顯示「現在幾點」）。
// wifi_config.h 已列在 .gitignore，不會被提交。留空則不連線，時間顯示 "--:--"。
#pragma once
#define WIFI_SSID ""
#define WIFI_PASS ""

// 1 = 開機時連 WiFi 校時；0 = 完全不啟動 WiFi（排查黑屏用）
#define WIFI_ENABLE 1
