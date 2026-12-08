// ws.h - F3 開放式問答：和筆電伺服器的 WebSocket 連線（協定見計劃書，加上 id 欄位對應每一輪問答）
//
//   ESP32 → 筆電   {"type":"listen_start","id":N,"rate":16000}
//                  二進位音訊幀（16 kHz, 16-bit, 單聲道 PCM，錄好的這段話）
//                  {"type":"listen_end","id":N}
//                  {"type":"cancel","id":N}          （這輪不要了：逾時、離線…）
//                  {"type":"text","text":"...","id":N}  不錄音，直接送文字（本機指令「現在幾點」請筆電念時間）
//                  {"type":"announce_ok","id":A}      有空，可以開始主動提醒（回應 announce）
//   筆電 → ESP32   {"type":"stt","text":"...","id":N}  語音轉文字；text 空白 = 沒聽到內容
//                  {"type":"timer","seconds":N,"id":N}  開始計時（0 = 取消）→ EV_TIMER_SET
//                  {"type":"announce","id":A}         筆電有提醒要講（起床、課表、吃藥）→ EV_ANNOUNCE；
//                                                      待機時回 announce_ok，之後照一般回覆收 reply / 語音 / tts_end
//                  {"type":"reply","text":"...","emotion":"happy","id":N}
//                  二進位音訊幀（TTS 語音，同上格式）→ 喇叭
//                  {"type":"tts_end","id":N}
//                  {"type":"error","message":"...","id":N}
//
// 轉成狀態機事件：上傳完成 EV_UPLOAD_DONE、上傳失敗 EV_TIMEOUT、stt 空白或 error → EV_NOSPEECH、
// reply → EV_REPLY_OK、tts_end 且喇叭播完 → EV_TTS_END。
// 伺服器網址在 wifi_config.h 的 SERVER_URL（例如 "ws://192.168.1.23:8765"）；沒填就停用，S4~S6 用模擬。
#pragma once
#include <Arduino.h>
#include <atomic>
#include "esp_websocket_client.h"
#include "cJSON.h"
#include "wifi_config.h"
#include "dualserial.h"
#include "speaker.h"
#include "sr.h"
#include "robot.h"

#ifndef SERVER_URL
#define SERVER_URL ""
#endif

static esp_websocket_client_handle_t wsClient = nullptr;
static std::atomic<uint32_t> wsTurn{0};      // 目前這輪問答的編號（= 聆聽編號）；0 = 沒有進行中的問答
static std::atomic<bool> wsAudioOn{false};   // 收到 reply 之後才接受 TTS 語音
static std::atomic<bool> wsTtsEnd{false};    // 收到 tts_end，等喇叭播完再送 EV_TTS_END
static QueueHandle_t wsUpQ;                  // 要上傳的問答編號
static char wsText[96];                      // 非空 = 這輪送文字而不是錄音

static bool ws_enabled()   { return wsClient != nullptr; }
static bool ws_connected() { return wsClient && esp_websocket_client_is_connected(wsClient); }

static bool wsSendJson(const char *type, uint32_t id, uint32_t timeoutMs = 2000) {
  char msg[96];
  int n = snprintf(msg, sizeof(msg), "{\"type\":\"%s\",\"id\":%lu,\"rate\":16000}", type, (unsigned long)id);
  return ws_connected() && esp_websocket_client_send_text(wsClient, msg, n, pdMS_TO_TICKS(timeoutMs)) >= 0;
}

// ───────── 收到的訊息 ─────────
static void wsOnText(const char *s, int len) {
  cJSON *j = cJSON_ParseWithLength(s, len);
  if (!j) { Con.println("WS: 收到無法解析的 JSON"); return; }
  const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(j, "type"));
  cJSON *idItem = cJSON_GetObjectItem(j, "id");
  if (type && !strcmp(type, "announce") && cJSON_IsNumber(idItem)) {   // 主動提醒：還不屬於任何一輪，先交給狀態機決定
    post(EV_ANNOUNCE, (int)idItem->valuedouble);
    cJSON_Delete(j);
    return;
  }
  uint32_t turn = wsTurn;
  bool mine = turn && (!cJSON_IsNumber(idItem) || (uint32_t)idItem->valuedouble == turn);
  const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(j, "text"));
  if (!type || !mine) { cJSON_Delete(j); return; }      // 不是這一輪的（例如已取消）：丟掉

  if (!strcmp(type, "stt")) {
    Con.printf("WS: 聽到「%s」\n", text ? text : "");
    if (!text || !text[0]) post(EV_NOSPEECH);
  } else if (!strcmp(type, "reply")) {
    const char *emo = cJSON_GetStringValue(cJSON_GetObjectItem(j, "emotion"));
    strlcpy(reply.text, text ? text : "", sizeof(reply.text));
    strlcpy(reply.emotion, emo ? emo : "neutral", sizeof(reply.emotion));
    reply.sim = false;
    Con.printf("WS: 回覆 [%s]「%s」\n", reply.emotion, reply.text);
    wsAudioOn = true;
    post(EV_REPLY_OK);
  } else if (!strcmp(type, "timer")) {
    cJSON *sec = cJSON_GetObjectItem(j, "seconds");
    if (cJSON_IsNumber(sec)) post(EV_TIMER_SET, (int)sec->valuedouble);
  } else if (!strcmp(type, "tts_end")) {
    wsAudioOn = false;
    wsTtsEnd = true;
  } else if (!strcmp(type, "error")) {
    const char *m = cJSON_GetStringValue(cJSON_GetObjectItem(j, "message"));
    Con.printf("WS: 伺服器錯誤：%s\n", m ? m : "?");
    wsAudioOn = false;
    post(EV_NOSPEECH);
  }
  cJSON_Delete(j);
}

// TTS 語音：送進喇叭串流。訊框可能從奇數位元組切開，要把半個取樣接起來
static void wsOnAudio(const uint8_t *p, int len) {
  static int16_t buf[512];
  static int carry = -1;                     // 上一段剩下的半個取樣（低位元組），-1 = 沒有
  if (!wsAudioOn) { carry = -1; return; }
  while (len > 0) {
    int n = 0;
    if (carry >= 0) { buf[n++] = (int16_t)(carry | (p[0] << 8)); p++; len--; carry = -1; }
    int k = min(len / 2, (int)(sizeof(buf) / 2) - n);
    memcpy(buf + n, p, k * 2);
    n += k; p += k * 2; len -= k * 2;
    if (len == 1) { carry = p[0]; p++; len = 0; }
    if (n && spk_play_pcm(buf, n, pdMS_TO_TICKS(3000)) < (size_t)n) Con.println("WS: 喇叭緩衝滿，語音有漏");
  }
}

static void wsEvent(void *, esp_event_base_t, int32_t id, void *data) {
  auto *d = (esp_websocket_event_data_t *)data;
  static char txt[2048];
  static int txtLen = 0;
  static uint8_t lastOp = 0;
  switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:    Con.println("WS: 已連上筆電伺服器"); break;
    case WEBSOCKET_EVENT_DISCONNECTED: Con.println("WS: 與筆電斷線，稍後重連"); wsAudioOn = false; break;
    case WEBSOCKET_EVENT_DATA: {
      if (d->op_code == 0x1 || d->op_code == 0x2) lastOp = d->op_code;
      else if (d->op_code != 0x0) break;                          // ping / pong / close
      if (lastOp == 0x2) { wsOnAudio((const uint8_t *)d->data_ptr, d->data_len); break; }
      if (d->payload_offset == 0) txtLen = 0;                     // 一則文字訊息可能分好幾段送來
      int n = min(d->data_len, (int)sizeof(txt) - txtLen);
      memcpy(txt + txtLen, d->data_ptr, n);
      txtLen += n;
      if (d->payload_offset + d->data_len >= d->payload_len) { wsOnText(txt, txtLen); txtLen = 0; }
      break;
    }
  }
}

// ───────── 上傳錄音（獨立任務，不卡畫面）─────────
static bool wsUpload(uint32_t turn) {
  if (wsText[0]) {                                                // 送文字
    char msg[160];
    int len = snprintf(msg, sizeof(msg), "{\"type\":\"text\",\"id\":%lu,\"text\":\"%s\"}", (unsigned long)turn, wsText);
    wsText[0] = 0;
    return ws_connected() && esp_websocket_client_send_text(wsClient, msg, len, pdMS_TO_TICKS(2000)) >= 0;
  }
  const int16_t *pcm; size_t n;
  sr_recording(&pcm, &n);
  if (!n || !wsSendJson("listen_start", turn)) return false;
  const size_t step = 1600;                                       // 每幀 0.1 秒
  for (size_t off = 0; off < n; off += step) {
    if (wsTurn != turn) return false;                             // 被取消
    int len = (int)(min(step, n - off) * sizeof(int16_t));
    if (esp_websocket_client_send_bin(wsClient, (const char *)(pcm + off), len, pdMS_TO_TICKS(2000)) < 0) return false;
  }
  return wsSendJson("listen_end", turn);
}

static void wsUpTask(void *) {
  uint32_t turn;
  for (;;) {
    xQueueReceive(wsUpQ, &turn, portMAX_DELAY);
    uint32_t t0 = millis();
    bool ok = wsUpload(turn);
    if (wsTurn != turn) continue;                                 // 已取消，不回報
    if (ok) Con.printf("WS: 上傳完成（%lu ms）\n", (unsigned long)(millis() - t0));
    else Con.println("WS: 上傳失敗");
    post(ok ? EV_UPLOAD_DONE : EV_TIMEOUT);
  }
}

// ───────── 對外介面（狀態機呼叫）─────────
static void ws_begin() {
  if (!SERVER_URL[0]) { Con.println("WS: wifi_config.h 沒填 SERVER_URL，問答用鍵盤模擬"); return; }
  esp_websocket_client_config_t cfg = {};
  cfg.uri = SERVER_URL;
  cfg.reconnect_timeout_ms = 3000;
  cfg.network_timeout_ms = 5000;
  cfg.ping_interval_sec = 3;
  cfg.pingpong_timeout_sec = 10;                                  // 10 秒沒回應就算斷線
  cfg.buffer_size = 4096;
  cfg.task_stack = 6144;
  cfg.task_prio = 5;
  cfg.task_core_id_set = true; cfg.task_core_id = 0;              // 核心0；畫面在核心1
  wsClient = esp_websocket_client_init(&cfg);
  if (!wsClient) { Con.println("WS: 初始化失敗"); return; }
  esp_websocket_register_events(wsClient, WEBSOCKET_EVENT_ANY, wsEvent, nullptr);
  wsUpQ = xQueueCreate(2, sizeof(uint32_t));
  // 上傳任務只做網路傳送，堆疊放 PSRAM 省內部 RAM；失敗再退回內部 RAM
  if (xTaskCreatePinnedToCoreWithCaps(wsUpTask, "wsup", 4096, nullptr, 4, nullptr, 0, MALLOC_CAP_SPIRAM) != pdPASS)
    xTaskCreatePinnedToCore(wsUpTask, "wsup", 4096, nullptr, 4, nullptr, 0);
  esp_websocket_client_start(wsClient);
  Con.printf("WS: 連線到 %s\n", SERVER_URL);
}

// S4：開始一輪問答（上傳這次聆聽的錄音）
static void ws_begin_turn(uint32_t turn) {
  wsAudioOn = false; wsTtsEnd = false;
  wsTurn = turn;
  xQueueSend(wsUpQ, &turn, 0);
}

// S4：開始一輪問答，但不上傳錄音，直接送一段文字給筆電（text 不能有引號、反斜線）
static void ws_text_turn(uint32_t turn, const char *text) {
  strlcpy(wsText, text, sizeof(wsText));
  ws_begin_turn(turn);
}

// 接受筆電的主動提醒：把這則提醒當成一輪問答（之後的 reply / 語音 / tts_end 都用這個編號）
static void ws_accept_announce(uint32_t id) {
  wsAudioOn = false; wsTtsEnd = false;
  wsTurn = id;
  wsSendJson("announce_ok", id, 200);
}

// 離開問答（正常結束、逾時、離線）：之後收到這輪的訊息一律丟掉，也請伺服器停止
static void ws_cancel() {
  uint32_t turn = wsTurn.exchange(0);
  wsAudioOn = false; wsTtsEnd = false;
  if (turn) wsSendJson("cancel", turn, 50);      // 在主迴圈呼叫，不能等太久
}

// 主迴圈呼叫：TTS 播完 → EV_TTS_END
static void ws_poll() {
  if (wsTtsEnd && !spk_active()) { wsTtsEnd = false; post(EV_TTS_END); }
}
