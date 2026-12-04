// console.h - 序列埠 115200 鍵盤：模擬事件 + 表情除錯
//  w 喚醒   k 下一個本機指令命中   u 指令沒命中(上傳筆電)   y 筆電回覆(emotion 輪流換)
//  g 聽不懂(STT 空白)   x 逾時   t 摸頭   n 切換 網路 通/斷   v 顯示音量   ? 說明
//  除錯：1~9 a b c 直接顯示表情（待機 聆聽 思考 說話 開心 生氣 睡覺 離線 驚訝 興奮 困惑 害羞）
//        d 表情輪播 demo
#pragma once
#include <Arduino.h>
#include "robot.h"

static const char *const kFaceName[FACE_COUNT] = {"待機", "聆聽", "思考", "說話", "開心", "生氣", "睡覺", "離線",
                                                  "驚訝", "興奮", "困惑", "害羞"};
static const uint32_t kDemoIntervalMs = 3500;

static bool demo = false;
static OneShot demoTimer;

static void console_help() {
  Serial.println("w 喚醒 | k 本機指令命中(輪流) | u 沒命中→上傳 | y 筆電回覆(emotion輪流) | g 聽不懂 | x 逾時");
  Serial.println("t 摸頭 | n 網路通/斷 | v 音量 | d 輪播 | 1~9 a b c 直接顯示表情");
}

static void demo_next() {
  static int idx = 0;
  face.set((Face)idx);
  idx = (idx + 1) % FACE_COUNT;
  demoTimer.start(kDemoIntervalMs);
}

static void demo_set(bool on) {
  demo = on;
  Serial.printf("demo %s\n", on ? "ON" : "OFF");
  if (on) demo_next();
  else { demoTimer.stop(); robot_restore_face(); }
}

static void handleKey(char c) {
  static int cmdIdx = 0, emoIdx = 0;
  static const char *const emos[] = {"neutral", "happy", "excited", "surprise", "confused", "shy", "angry"};
  static const int emoCount = sizeof(emos) / sizeof(emos[0]);

  int k = (c >= '1' && c <= '9') ? c - '1' : (c >= 'a' && c <= 'c') ? c - 'a' + 9 : -1;
  if (k >= 0 && k < FACE_COUNT) {
    demo = false; demoTimer.stop();
    face.set((Face)k);
    Serial.printf("除錯表情: %s\n", kFaceName[k]);
    return;
  }
  switch (c) {
    case 'w': post(EV_WAKE); break;
    case 'k': post(EV_CMD_HIT, cmdIdx); cmdIdx = (cmdIdx + 1) % CMD_NUM; break;
    case 'u': post(EV_CMD_MISS); break;
    case 'y':
      strlcpy(reply.emotion, emos[emoIdx], sizeof(reply.emotion));
      Serial.printf("  reply.emotion=%s\n", reply.emotion);
      emoIdx = (emoIdx + 1) % emoCount;
      post(EV_REPLY_OK); break;
    case 'g': post(EV_NOSPEECH); break;
    case 'x': post(EV_TIMEOUT); break;
    case 't': post(EV_TOUCH); break;
    case 'n':
      wifiOk = !wifiOk;
      Serial.printf("網路 %s\n", wifiOk ? "恢復" : "中斷");
      post(wifiOk ? EV_WIFI_UP : EV_WIFI_DOWN); break;
    case 'v': Serial.printf("音量=%d\n", volume); break;
    case 'd': demo_set(!demo); break;
    case '?': console_help(); break;
  }
}

static void console_poll() {
  while (Serial.available()) handleKey(Serial.read());
  if (demo && demoTimer.expired()) demo_next();
}
