// prof.h - 效能量測（期末報告 4.7 節／第五章用）：用 esp_timer_get_time() 累計各模組花的 CPU 時間
//   序列埠按 P：印出上次按 P 以來的平均耗時並歸零
//   序列埠按 L：接下來 6 秒每幀印出「播放音量 → 嘴型」，量嘴型同步（lip,<ms>,<音量 0..1>,<嘴型 0..1>）
// 只做加總，不印東西，平常不影響運作。
#pragma once
#include <stdint.h>
#include "esp_timer.h"

struct ProfSlot { uint64_t us = 0; uint32_t n = 0; };   // 只是統計：跨核心讀到半更新的值也無妨

// 核心 0（sr 任務）
static ProfSlot profMicPre;     // A111 音訊前處理：右移、飽和、平方累加、開根號（不含 I2S 等待）
static ProfSlot profMn;         // A113 MultiNet detect()
// 核心 1（主迴圈 draw_frame）
static ProfSlot profFrame;      // 整幀 draw_frame()
static ProfSlot profUpdate;     // A231 face.update() + prepare()
static ProfSlot profRaster;     // A232 face.raster()（每條帶狀緩衝累加 → 以幀為單位）
static ProfSlot profRing;       // A241 ring_band()
static ProfSlot profOverlay;    // A233 疊加音量／時間
static ProfSlot profWait;       // 等 SPI DMA（lcdBeginRows + lcdBandBuf）
static ProfSlot profRows;       // 每幀實際重畫的列數（us 欄位拿來存列數）

static inline int64_t prof_now() { return esp_timer_get_time(); }
static inline void prof_add(ProfSlot &s, int64_t t0) { s.us += (uint64_t)(prof_now() - t0); s.n++; }
static inline void prof_add_us(ProfSlot &s, uint64_t us, bool count = true) { s.us += us; if (count) s.n++; }

static int64_t profLipUntil = 0;   // L 鍵：嘴型記錄到這個時間（us）
