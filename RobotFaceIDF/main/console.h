// console.h - 序列埠 115200 鍵盤：模擬事件 + 表情除錯
//  w 喚醒   k 下一個本機指令命中   u 指令沒命中(上傳筆電)   y 筆電回覆(emotion 輪流換)
//  g 聽不懂(STT 空白)   x 逾時   t 摸頭   + / - 上滑/下滑(音量)   n 網路 通/斷（見 net.h）   v 顯示音量   p 試聽提示音(輪流)   ? 說明
//  m 記憶體：內部 RAM / PSRAM 剩多少、各任務堆疊還剩多少（調堆疊大小用）
//  除錯：1~9 a b c e 直接顯示表情（待機 聆聽 思考 說話 開心 生氣 睡覺 離線 驚訝 興奮 困惑 害羞 溫柔）
//  r 計時 10 秒（測試外圈倒數和鬧鈴）
//        d 表情輪播 demo
#pragma once
#include <Arduino.h>
#include "dualserial.h"
#include "robot.h"
#include "net.h"
#include "esp_heap_caps.h"
#include "prof.h"

static const char *const kFaceName[FACE_COUNT] = {"待機", "聆聽", "思考", "說話", "開心", "生氣", "睡覺", "離線",
                                                  "驚訝", "興奮", "困惑", "害羞", "溫柔"};
static const uint32_t kDemoIntervalMs = 3500;

static bool demo = false;
static OneShot demoTimer;

static void console_help() {
  Con.println("w 喚醒 | k 本機指令命中(輪流) | u 沒命中→上傳 | y 筆電回覆(emotion輪流) | g 聽不懂 | x 逾時");
  Con.println("t 摸頭 | + / - 上滑/下滑調音量 | n 網路通/斷 | v 音量 | p 試聽提示音 | d 輪播 | m 記憶體 | P 效能 | L 嘴型記錄 | 1~9 a b c e 直接顯示表情 | r 計時 10 秒");
  Con.println("（實機：說喚醒詞或按 BOOT 鍵 = 喚醒）");
}

static void demo_next() {
  static int idx = 0;
  face.set((Face)idx);
  idx = (idx + 1) % FACE_COUNT;
  demoTimer.start(kDemoIntervalMs);
}

static void demo_set(bool on) {
  demo = on;
  Con.printf("demo %s\n", on ? "ON" : "OFF");
  if (on) demo_next();
  else { demoTimer.stop(); robot_restore_face(); }
}

// 記憶體報告：剩餘 / 開機以來最低 / 最大連續區塊；堆疊數字 = 開機以來最少還剩幾 bytes（太接近 0 會當機，太多可以調小）
static void mem_report() {
  auto heap = [](const char *name, uint32_t caps) {
    Con.printf("  %-6s 剩 %6u  最低 %6u  最大區塊 %6u\n", name, (unsigned)heap_caps_get_free_size(caps),
               (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
  };
  Con.println("記憶體（bytes）：");
  heap("內部", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heap("DMA", MALLOC_CAP_DMA);
  heap("PSRAM", MALLOC_CAP_SPIRAM);
  static const char *const tasks[] = {"loopTask", "sr", "spk", "wsup", "websocket_task", "tiT", "wifi", "sys_evt", "esp_timer"};
  Con.print("堆疊剩餘：");
  for (auto *t : tasks) {
    TaskHandle_t h = xTaskGetHandle(t);
    if (h) Con.printf(" %s=%u", t, (unsigned)uxTaskGetStackHighWaterMark(h));
  }
  Con.println();
}

// P：各模組平均耗時（上次按 P 以來），印完歸零
static void prof_report() {
  static int64_t since = 0;
  int64_t now = prof_now();
  double sec = since ? (now - since) / 1e6 : 0;
  auto avg = [](const ProfSlot &s) { return s.n ? (double)s.us / s.n : 0.0; };
  Con.printf("prof 期間 %.1f s\n", sec);
  Con.printf("prof,mic_pre,%u,%.1f\n", (unsigned)profMicPre.n, avg(profMicPre));
  Con.printf("prof,mn_detect,%u,%.1f\n", (unsigned)profMn.n, avg(profMn));
  Con.printf("prof,frame,%u,%.1f\n", (unsigned)profFrame.n, avg(profFrame));
  Con.printf("prof,update,%u,%.1f\n", (unsigned)profUpdate.n, avg(profUpdate));
  Con.printf("prof,raster,%u,%.1f\n", (unsigned)profRaster.n, avg(profRaster));
  Con.printf("prof,ring,%u,%.1f\n", (unsigned)profRing.n, avg(profRing));
  Con.printf("prof,overlay,%u,%.1f\n", (unsigned)profOverlay.n, avg(profOverlay));
  Con.printf("prof,spi_wait,%u,%.1f\n", (unsigned)profWait.n, avg(profWait));
  Con.printf("prof,rows,%u,%.1f\n", (unsigned)profRows.n, avg(profRows));
  for (ProfSlot *s : {&profMicPre, &profMn, &profFrame, &profUpdate, &profRaster, &profRing, &profOverlay, &profWait, &profRows}) {
    s->us = 0; s->n = 0;
  }
  since = now;
}

static void handleKey(char c) {
  static int cmdIdx = 0, emoIdx = 0, sndIdx = 0;
  static const char *const emos[] = {"neutral", "happy", "excited", "surprise", "confused", "shy", "angry", "caring"};
  static const int emoCount = sizeof(emos) / sizeof(emos[0]);

  int k = (c >= '1' && c <= '9') ? c - '1' : (c >= 'a' && c <= 'c') ? c - 'a' + 9 : c == 'e' ? 12 : -1;
  if (k >= 0 && k < FACE_COUNT) {
    demo = false; demoTimer.stop();
    face.set((Face)k);
    Con.printf("除錯表情: %s\n", kFaceName[k]);
    return;
  }
  switch (c) {
    case 'w': post(EV_WAKE); break;
    case 'k': post(EV_CMD_HIT, cmdIdx); cmdIdx = (cmdIdx + 1) % CMD_NUM; break;
    case 'u': post(EV_CMD_MISS); break;
    case 'y':
      strlcpy(reply.emotion, emos[emoIdx], sizeof(reply.emotion));
      strlcpy(reply.text, "（模擬回覆）", sizeof(reply.text));
      reply.sim = true;
      Con.printf("  reply.emotion=%s\n", reply.emotion);
      emoIdx = (emoIdx + 1) % emoCount;
      post(EV_REPLY_OK); break;
    case 'g': post(EV_NOSPEECH); break;
    case 'x': post(EV_TIMEOUT); break;
    case 't': post(EV_TOUCH); break;
    case '+': post(EV_VOL_UP); break;
    case '-': post(EV_VOL_DOWN); break;
    case 'n': net_toggle(); break;
    case 'r': timer_start(10); break;
    case 'v': Con.printf("音量=%d\n", volume); break;
    case 'p':
      Con.printf("提示音: %s\n", kSoundName[sndIdx]);
      spk_play((Sound)sndIdx);
      sndIdx = (sndIdx + 1) % SND_COUNT; break;
    case 'd': demo_set(!demo); break;
    case 'm': mem_report(); break;
    case 'P': prof_report(); break;
    case 'L': profLipUntil = prof_now() + 6000000; Con.println("嘴型記錄 6 秒"); break;
    case '?': console_help(); break;
  }
}

static void console_poll() {
  while (Con.available()) handleKey(Con.read());
  if (demo && demoTimer.expired()) demo_next();
}
