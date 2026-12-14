// sr.h - F1 自訂喚醒詞 + F2 本機指令辨識（都用 ESP-SR MultiNet7 中文）+ INMP441 收音（I2S0, 16 kHz）
//
// 喚醒詞不用 WakeNet（只能用樂鑫現成的詞），改用 MultiNet：喚醒詞也是一條「指令」，用拼音自己填。
//   待機模式：MultiNet 持續聽，只接受喚醒詞 → sr_on_wake()
//   指令模式：進入 S2_LISTEN 時呼叫 sr_start()（回傳本次聆聽的編號），只接受本機指令；
//             離開 S2 時 sr_stop() 回到待機模式。
// 結果透過 callback 回報（在 sr 任務裡呼叫），session = 產生結果的那次聆聽編號：
//   sr_on_wake()              聽到喚醒詞
//   sr_on_hit(cmd, session)   命中本機指令（cmd 見 commands.h）
//   sr_on_miss(session)       有人說話但沒命中任何指令（→ 上傳筆電）；說完後安靜 0.9 秒就回報，不等滿 5.5 秒
// 聆聽期間的聲音會錄進 PSRAM（sr_recording()），沒命中指令時由 ws.h 上傳給筆電。
// 完全沒人說話的情況不回報，由 S2 的 6 秒計時器處理（EV_TIMEOUT）。
// 喇叭出聲時（spk_active）暫停辨識，避免機器人聽到自己的聲音而誤觸發。
#pragma once
#include "prof.h"
#include <Arduino.h>
#include <atomic>
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "model_path.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "commands.h"
#include "dualserial.h"
#include "speaker.h"

#define SR_PIN_SCK 4
#define SR_PIN_WS  5
#define SR_PIN_SD  6

void sr_on_wake();                             // 由 robot.h 實作
void sr_on_hit(int cmd, uint32_t session);
void sr_on_miss(uint32_t session);

// ───────── 喚醒詞：改這裡 ─────────
// 拼音、不加聲調、空格分隔。可以放好幾種說法。
// 建議 3~5 個音節、日常少講、不要和下面的指令太像（疊字最好，例如「皮卡皮卡」）。
static const char *const kWakePhrases[] = {
  "mi qi mi qi",                // 咪奇咪奇（和角色名字一致）
};

// ───────── 本機指令 ─────────
// MultiNet7 中文用「拼音、空格分隔」；同一個指令可以有多種說法
static const struct { int id; const char *pinyin; } kSrCmds[] = {
  {CMD_HAPPY,  "kai xin yi dian"},
  {CMD_ANGRY,  "sheng qi"},
  {CMD_SLEEP,  "shui jiao"},
  {CMD_WAKEUP, "qi chuang"},
  {CMD_LOUD,   "da sheng yi dian"},
  {CMD_SOFT,   "xiao sheng yi dian"},
  {CMD_SOFT,   "xiao yi dian sheng"},
  {CMD_QUIET,  "an jing"},
  {CMD_TIME,   "xian zai ji dian"},
  {CMD_TIMER1, "ji shi yi fen zhong"},       // 其他長度（十秒、二十分鐘…）由筆電聽懂後送 timer 訊息
  {CMD_TIMER3, "ji shi san fen zhong"},
  {CMD_TIMER5, "ji shi wu fen zhong"},
  {CMD_TIMER_STOP, "qu xiao ji shi"},
  {CMD_TIMER_STOP, "ting zhi ji shi"},
};

static const int kSrWakeId    = 99;          // 喚醒詞在 MultiNet 裡的編號（不能和指令編號重複）
static const int kSrTimeoutMs = 5500;        // MultiNet 自己的逾時（略小於 S2 的 6 秒）
static const int kSrMicShift  = 14;          // INMP441 24-bit 左對齊 32-bit → 16-bit 的位移（越小越大聲）
static const int kSrVadRms    = 350;         // 判定「有人說話」的 RMS 門檻
static const int kSrEndSilenceMs = 900;      // 說完話後安靜多久就算講完（不必等 MultiNet 5.5 秒逾時）
static const int kSrSpkGuardMs   = 350;      // 喇叭停了以後再丟掉這麼久的麥克風聲音（擋自己說話的尾巴 / 回音）
static const int kSrRecMaxSamples = 16000 * 8;   // 錄音上限 8 秒（PSRAM，256 KB）

static i2s_chan_handle_t srRx;
static std::atomic<uint32_t> srWant{0};      // 目前要辨識的聆聽編號；0 = 待機模式（只聽喚醒詞）

// 錄音：每次聆聽重新開始，存到這次聆聽結束為止；沒命中指令時上傳這段給筆電
static int16_t *srRec = nullptr;
static std::atomic<size_t> srRecLen{0};
static void sr_recording(const int16_t **pcm, size_t *n) { *pcm = srRec; *n = srRec ? (size_t)srRecLen : 0; }

static uint32_t sr_start() {
  static uint32_t seq = 0;
  if (++seq == 0) ++seq;
  srWant = seq;
  return seq;
}
static void sr_stop() { srWant = 0; }

static bool srMicInit() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = 6; cc.dma_frame_num = 256;
  if (i2s_new_channel(&cc, nullptr, &srRx) != ESP_OK) return false;
  i2s_std_config_t sc = {};
  sc.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000);
  sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
  sc.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;           // L/R 腳接 GND → 左聲道
  sc.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  sc.gpio_cfg.bclk = (gpio_num_t)SR_PIN_SCK;
  sc.gpio_cfg.ws   = (gpio_num_t)SR_PIN_WS;
  sc.gpio_cfg.dout = I2S_GPIO_UNUSED;
  sc.gpio_cfg.din  = (gpio_num_t)SR_PIN_SD;
  if (i2s_channel_init_std_mode(srRx, &sc) != ESP_OK) return false;
  return i2s_channel_enable(srRx) == ESP_OK;
}

static void srFail(const char *why) {
  Con.printf("SR: %s（語音功能停用，只能用 BOOT 鍵 / 鍵盤）\n", why);
  vTaskDelete(nullptr);
}

// 讀一塊音訊並轉成 16-bit；rms 回傳這塊的音量
static bool srReadChunk(int32_t *raw, int16_t *pcm, int n, int &rms) {
  size_t got = 0, need = n * sizeof(int32_t);
  if (i2s_channel_read(srRx, raw, need, &got, 200) != ESP_OK || got < need) return false;
  int64_t tp = prof_now();
  uint64_t sum = 0;                                  // 整數累加：S3 的 FPU 只有單精度，double 是軟體模擬
  for (int i = 0; i < n; i++) {
    int32_t v = raw[i] >> kSrMicShift;
    if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
    pcm[i] = (int16_t)v; sum += (uint32_t)(v * v);
  }
  rms = (int)sqrtf((float)(sum / n));
  prof_add(profMicPre, tp);
  return true;
}

static void srTask(void *) {
  srmodel_list_t *models = esp_srmodel_init("model");
  if (!models) srFail("讀不到 model 分割區（沒燒？）");
  char *name = esp_srmodel_filter(models, ESP_MN_PREFIX, ESP_MN_CHINESE);
  if (!name) srFail("找不到中文 MultiNet 模型");
  auto *mn = esp_mn_handle_from_name(name);
  if (!mn) srFail("取得 MultiNet 介面失敗");
  model_iface_data_t *md = mn->create(name, kSrTimeoutMs);
  if (!md) srFail("MultiNet 建立失敗（記憶體不足？）");

  esp_mn_commands_alloc(mn, md);
  for (auto *p : kWakePhrases) esp_mn_commands_add(kSrWakeId, p);
  for (auto &c : kSrCmds) esp_mn_commands_add(c.id, c.pinyin);
  esp_mn_error_t *err = esp_mn_commands_update();
  if (err && err->num) {
    for (int i = 0; i < err->num; i++) Con.printf("SR: 指令加入失敗: %s\n", err->phrases[i]->string);
  }

  const int chunk = mn->get_samp_chunksize(md);       // 每次餵的取樣數（16 kHz, int16）
  Con.printf("SR: model=%s chunk=%d 喚醒詞=\"%s\"\n", name, chunk, kWakePhrases[0]);
  int16_t *pcm = (int16_t *)heap_caps_malloc(chunk * sizeof(int16_t), MALLOC_CAP_INTERNAL);
  int32_t *raw = (int32_t *)heap_caps_malloc(chunk * sizeof(int32_t), MALLOC_CAP_INTERNAL);
  if (!pcm || !raw) srFail("記憶體不足");
  srRec = (int16_t *)heap_caps_malloc(kSrRecMaxSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  if (!srRec) Con.println("SR: 錄音緩衝配置失敗（問答功能無法上傳）");

  const int chunkMs = chunk * 1000 / 16000;
  uint32_t session = UINT32_MAX;                       // 目前模式：0 = 待機，其他 = 聆聽編號；初值強制第一次 clean
  bool heardSpeech = false, muted = false;
  int guardMs = 0;
  int loud = 0, quietMs = 0, rms;
  for (;;) {
    uint32_t want = srWant;
    if (want != session) {
      session = want; mn->clean(md); heardSpeech = false; loud = 0; quietMs = 0;
      if (session) srRecLen = 0;                       // 新的聆聽：重新錄音
    }

    if (!srReadChunk(raw, pcm, chunk, rms)) continue;
    if (spk_active()) { muted = true; guardMs = kSrSpkGuardMs; continue; }   // 喇叭出聲中：丟掉這段，免得聽到自己的聲音
    if (guardMs > 0) { guardMs -= chunkMs; continue; }  // 喇叭剛停：麥克風緩衝裡還有回音，再丟一小段
    if (muted) {
      muted = false; mn->clean(md); loud = 0; quietMs = 0;
      if (!heardSpeech && session) srRecLen = 0;       // 還沒開口：喇叭前錄到的也不要
      heardSpeech = false;
    }
    if (rms > kSrVadRms) { quietMs = 0; if (++loud >= 3) heardSpeech = true; }   // 連續 3 塊(~0.1 s)夠大聲才算說話
    else { loud = 0; quietMs += chunkMs; }

    if (session && srRec) {                            // 聆聽中：錄音
      size_t len = srRecLen, n = min((size_t)chunk, kSrRecMaxSamples - len);
      memcpy(srRec + len, pcm, n * sizeof(int16_t));
      srRecLen = len + n;
    }

    int64_t tmn = prof_now();
    esp_mn_state_t st = mn->detect(md, pcm);
    prof_add(profMn, tmn);
    if (srWant != session) continue;                   // 辨識期間模式已改變，丟棄結果

    // 聆聽中：說過話、而且已經安靜一段時間 → 當作講完了，沒命中指令就上傳
    if (session && st != ESP_MN_STATE_DETECTED && heardSpeech && quietMs >= kSrEndSilenceMs) {
      if (srWant.compare_exchange_strong(want, 0)) {
        // 錄音尾巴那段安靜不用上傳（筆電也少算一段），留 0.25 秒緩衝
        size_t tail = (size_t)(quietMs - 250) * 16, len = srRecLen;
        srRecLen = len > tail ? len - tail : len;
        Con.printf("SR: 講完了（%.1f 秒），沒命中指令\n", srRecLen / 16000.0f);
        sr_on_miss(session);
      }
      continue;
    }

    if (st == ESP_MN_STATE_DETECTED) {
      esp_mn_results_t *r = mn->get_results(md);
      int id = (r && r->num > 0) ? r->command_id[0] : -1;
      bool isWake = id == kSrWakeId;

      if (session == 0) {                              // ── 待機：只認喚醒詞
        if (isWake) { Con.printf("SR: 喚醒 prob=%.2f\n", r->prob[0]); sr_on_wake(); }
        mn->clean(md);
      } else if (id >= 0 && !isWake && srWant.compare_exchange_strong(want, 0)) {   // ── 聆聽：只認本機指令
        Con.printf("SR: 命中 id=%d \"%s\" prob=%.2f\n", id, r->string, r->prob[0]);
        sr_on_hit(id, session);
      } else {
        mn->clean(md);                                 // 聆聽中又喊一次喚醒詞：忽略，繼續聽
      }
    } else if (st == ESP_MN_STATE_TIMEOUT) {
      if (session == 0) mn->clean(md);                 // 待機：逾時只是重新開始聽
      else if (srWant.compare_exchange_strong(want, 0) && heardSpeech)
        sr_on_miss(session);                           // 有說話卻沒命中 → 上傳；沒說話 → 交給 S2 計時器
    }
  }
}

static bool srInit() {
  if (!srMicInit()) { Con.println("SR: I2S 麥克風初始化失敗"); return false; }
  return xTaskCreatePinnedToCore(srTask, "sr", 8192, nullptr, 5, nullptr, 0) == pdPASS;   // 核心0；畫面在核心1
}
