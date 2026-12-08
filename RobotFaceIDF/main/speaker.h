// speaker.h - F5 喇叭播放：MAX98357A（I2S1, 16 kHz, 16-bit 單聲道）
//
//   spk_play(SND_xxx)        播放內建提示音（用合成音，不需要音檔）；會打斷正在播的聲音
//   spk_play_pcm(s, n, wait) 串流播放 PCM（之後 WebSocket 收到的 TTS 語音從這裡送進來）
//   spk_stop()               停止並清空
//   spk_set_volume(0~10)     音量（軟體增益）
//   spk_active()             正在出聲（含尾音）；語音辨識用來避免聽到自己的聲音
//   spk_level()              目前播放的音量 0~1（音量增益前的 RMS），給嘴型用
//
// 不播放時把功放的 SD 腳拉低（靜音 + 省電，也減少底噪）。
#pragma once
#include <Arduino.h>
#include <atomic>
#include "driver/i2s_std.h"
#include "freertos/stream_buffer.h"
#include "dualserial.h"

#define SPK_PIN_BCLK 15
#define SPK_PIN_LRC  16
#define SPK_PIN_DIN  17
#define SPK_PIN_SD   18      // 功放開關：高 = 播放，低 = 靜音

static const int      kSpkRate     = 16000;
static const float    kSpkMaxGain  = 0.5f;     // 音量 10 時的最大振幅比例；調太大，USB 供電可能掉壓讓板子重開
static const uint32_t kSpkTailMs   = 150;      // 最後一個聲音後多久關功放（也是「還在出聲」的判定時間）
static const size_t   kSpkStreamSz = 64 * 1024; // PCM 串流緩衝（約 2 秒，放 PSRAM）
static const float    kSpkToneAmp  = 8000;     // 提示音振幅（RMS 約 -15 dBFS，和伺服器正規化後的 TTS 語音 -14 dBFS 差不多大聲）

// ───────── 內建提示音：音符 {頻率 Hz, 長度 ms}，頻率 0 = 休止 ─────────
enum Sound { SND_BOOT, SND_WAKE, SND_OK, SND_HAPPY, SND_ANGRY, SND_SLEEP, SND_SURPRISE,
             SND_CONFUSED, SND_GIGGLE, SND_OFFLINE, SND_VOLUME, SND_ALARM, SND_COUNT };
struct Note { uint16_t hz, ms; };

static const Note kSndBoot[]     = {{523, 90}, {659, 90}, {784, 160}};                         // 開機：Do Mi Sol
static const Note kSndWake[]     = {{880, 70}, {1319, 120}};                                   // 開始聆聽：叮咚（上揚）
static const Note kSndOk[]       = {{1047, 60}, {1568, 90}};                                   // 收到指令
static const Note kSndHappy[]    = {{784, 70}, {988, 70}, {1175, 70}, {1568, 140}};            // 開心：上行琶音
static const Note kSndAngry[]    = {{233, 120}, {0, 40}, {196, 220}};                          // 生氣：低沉兩聲
static const Note kSndSleep[]    = {{784, 140}, {659, 140}, {523, 300}};                       // 睡覺：下行
static const Note kSndSurprise[] = {{600, 40}, {900, 40}, {1400, 120}};                        // 驚訝：快速上滑
static const Note kSndConfused[] = {{700, 120}, {0, 30}, {620, 90}, {880, 160}};               // 困惑：嗯？
static const Note kSndGiggle[]   = {{1200, 45}, {0, 25}, {1450, 45}, {0, 25}, {1700, 45}, {0, 25}, {2000, 70}};  // 摸頭笑聲
static const Note kSndOffline[]  = {{660, 150}, {0, 40}, {440, 280}};                          // 離線：下降兩聲
static const Note kSndVolume[]   = {{1000, 120}};                                              // 音量試聽
static const Note kSndAlarm[]    = {{1568, 110}, {0, 60}, {1568, 110}, {0, 60}, {1568, 110}, {0, 300},
                                    {1568, 110}, {0, 60}, {1568, 110}, {0, 60}, {2093, 260}};  // 計時到：嗶嗶嗶 嗶嗶嗶～

#define SND(a) {a, sizeof(a) / sizeof(a[0])}
static const struct { const Note *n; int count; } kSounds[SND_COUNT] = {
  SND(kSndBoot), SND(kSndWake), SND(kSndOk), SND(kSndHappy), SND(kSndAngry), SND(kSndSleep),
  SND(kSndSurprise), SND(kSndConfused), SND(kSndGiggle), SND(kSndOffline), SND(kSndVolume), SND(kSndAlarm),
};
#undef SND
static const char *const kSoundName[SND_COUNT] = {"開機", "聆聽", "收到", "開心", "生氣", "睡覺", "驚訝",
                                                  "困惑", "笑聲", "離線", "音量", "計時到"};

// ───────── 狀態 ─────────
static i2s_chan_handle_t spkTx;
static QueueHandle_t spkCmdQ;                // 要播的提示音
static StreamBufferHandle_t spkStream;       // PCM 串流
static std::atomic<uint32_t> spkGen{0};     // 每次停止 +1；比這個舊的聲音一律中止
struct SpkCmd { Sound snd; uint32_t gen; };
static std::atomic<bool> spkAmpOn{false};
static std::atomic<float> spkGain{0};
static std::atomic<bool> spkMuted{true};    // 音量 0：完全不播（功放也不開，免得有底噪、白白暫停語音辨識）
static std::atomic<float> spkLevel{0};     // 最近一段（約 16 ms）播放的 RMS，0~1，不受音量影響
static uint32_t spkLastMs = 0;               // 最後一次送出聲音的時間（只在播放任務裡用）

static void spkAmp(bool on) {
  digitalWrite(SPK_PIN_SD, on ? HIGH : LOW);
  spkAmpOn = on;
}

// 套音量後送進 I2S（會依取樣率阻塞，等於即時播放）
static void spkWrite(int16_t *s, int n) {
  if (!spkAmpOn) { spkAmp(true); delay(2); }           // 功放開機約 1 ms
  float g = spkGain, acc = 0;
  for (int i = 0; i < n; i++) { acc += (float)s[i] * s[i]; s[i] = (int16_t)(s[i] * g); }
  spkLevel = n ? sqrtf(acc / n) / 32768.0f : 0;
  size_t w;
  i2s_channel_write(spkTx, s, n * sizeof(int16_t), &w, portMAX_DELAY);
  spkLastMs = millis();
}

// 合成一個提示音：正弦波 + 4 ms 淡入淡出（避免爆音）
static void spkSynth(const SpkCmd &c) {
  const Sound snd = c.snd;
  static int16_t buf[256];
  const int fade = kSpkRate * 4 / 1000;
  for (int k = 0; k < kSounds[snd].count; k++) {
    const Note &nt = kSounds[snd].n[k];
    int total = kSpkRate * nt.ms / 1000;
    float ph = 0, dph = 2 * PI * nt.hz / kSpkRate;
    for (int i = 0; i < total; i += 256) {
      if (spkGen != c.gen) return;               // 被停止或被新的聲音打斷
      int n = min(256, total - i);
      for (int j = 0; j < n; j++) {
        int t = i + j;
        float env = min(1.0f, min(t, total - 1 - t) / (float)fade);
        buf[j] = nt.hz ? (int16_t)(sinf(ph) * env * kSpkToneAmp) : 0;
        ph += dph; if (ph > 2 * PI) ph -= 2 * PI;
      }
      spkWrite(buf, n);
    }
  }
}

static void spkTask(void *) {
  static int16_t buf[256];
  uint32_t drained = 0;
  for (;;) {
    if (spkGen != drained) {                             // 停止過：清掉串流裡剩下的資料
      drained = spkGen;
      while (xStreamBufferReceive(spkStream, buf, sizeof(buf), 0) > 0) {}
    }
    SpkCmd c;
    if (xQueueReceive(spkCmdQ, &c, 0) == pdTRUE) { if (c.gen == spkGen) spkSynth(c); continue; }
    size_t got = xStreamBufferReceive(spkStream, buf, sizeof(buf), pdMS_TO_TICKS(20));
    if (got >= sizeof(int16_t)) { spkWrite(buf, got / sizeof(int16_t)); continue; }
    spkLevel = 0;
    if (spkAmpOn && millis() - spkLastMs > kSpkTailMs) spkAmp(false);
  }
}

// ───────── 對外介面 ─────────
static void spk_set_volume(int v) {
  v = constrain(v, 0, 10);
  spkGain = kSpkMaxGain * (v / 10.0f) * (v / 10.0f);    // 平方：聽起來比較線性
  spkMuted = v == 0;
}

static void spk_stop() {
  if (!spkCmdQ) return;
  xQueueReset(spkCmdQ);
  spkGen++;
}

static void spk_play(Sound s) {
  if (!spkCmdQ || s >= SND_COUNT) return;
  spk_stop();
  if (spkMuted) return;
  SpkCmd c = {s, spkGen};
  xQueueSend(spkCmdQ, &c, 0);
}

// 串流 PCM（16 kHz, int16, 單聲道）；回傳實際送進去的取樣數
static size_t spk_play_pcm(const int16_t *s, size_t n, TickType_t wait) {
  if (!spkStream) return 0;
  if (spkMuted) return n;                                // 靜音：直接丟掉（當作已播）
  return xStreamBufferSend(spkStream, s, n * sizeof(int16_t), wait) / sizeof(int16_t);
}

static float spk_level() { return spkLevel; }
static bool spk_muted() { return spkMuted; }

static bool spk_active() {
  return spkAmpOn || (spkCmdQ && uxQueueMessagesWaiting(spkCmdQ)) ||
         (spkStream && xStreamBufferBytesAvailable(spkStream));
}

static bool spkInit() {
  pinMode(SPK_PIN_SD, OUTPUT);
  digitalWrite(SPK_PIN_SD, LOW);

  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  cc.dma_desc_num = 4; cc.dma_frame_num = 240;
  cc.auto_clear = true;                                  // 沒資料時送 0，不會重複播最後一段
  if (i2s_new_channel(&cc, &spkTx, nullptr) != ESP_OK) return false;
  i2s_std_config_t sc = {};
  sc.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSpkRate);
  sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  sc.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  sc.gpio_cfg.bclk = (gpio_num_t)SPK_PIN_BCLK;
  sc.gpio_cfg.ws   = (gpio_num_t)SPK_PIN_LRC;
  sc.gpio_cfg.dout = (gpio_num_t)SPK_PIN_DIN;
  sc.gpio_cfg.din  = I2S_GPIO_UNUSED;
  if (i2s_channel_init_std_mode(spkTx, &sc) != ESP_OK) return false;
  if (i2s_channel_enable(spkTx) != ESP_OK) return false;

  spkCmdQ = xQueueCreate(4, sizeof(SpkCmd));
  spkStream = xStreamBufferCreateWithCaps(kSpkStreamSz, 1, MALLOC_CAP_SPIRAM);
  if (!spkCmdQ || !spkStream) return false;
  return xTaskCreatePinnedToCore(spkTask, "spk", 4096, nullptr, 6, nullptr, 0) == pdPASS;
}
