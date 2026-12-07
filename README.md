# RobotFace 桌面語音機器人

ESP32-S3 桌面機器人：說喚醒詞（或按 BOOT 鍵）後聽指令，本機能辨識的指令直接演表情，其餘的話上傳筆電，由筆電做語音轉文字 → 小語言模型 → 文字轉語音，再把回答和語音傳回來播放。

```
RobotFaceIDF/   ESP32-S3 韌體（ESP-IDF + arduino-esp32 + esp-sr）
server/         筆電端問答伺服器（Python, WebSocket）
```

## 硬體

| 元件 | 用途 |
| --- | --- |
| ESP32-S3-DevKitC-1 (N16R8) | 主控 |
| 240×240 LCD + CST816S 觸控 | 表情、摸頭 |
| INMP441 麥克風（I2S0, 16 kHz） | 喚醒詞、指令辨識、錄音 |
| MAX98357A 喇叭（I2S1） | 提示音、TTS 語音 |
| 板載 RGB 燈（GPIO48） | 狀態燈 |
| BOOT 鍵（GPIO0） | 手動喚醒 / 打斷說話 |

## 環境安裝

### 韌體開發環境

| 項目 | 版本 / 說明 |
| --- | --- |
| ESP-IDF | 5.5 以上（目前用 5.5.5），裝在 `D:\esp\esp-idf` |
| 元件 | arduino-esp32 ^3.3、esp-sr ^2.0、esp_websocket_client ^1.4（第一次編譯自動下載） |
| 目標晶片 | esp32s3（已寫在 `sdkconfig.defaults`） |

1. 用 [ESP-IDF Windows 安裝程式](https://dl.espressif.com/dl/esp-idf/) 安裝 ESP-IDF 5.5，路徑選 `D:\esp\esp-idf`。
   裝在別的位置時，修改 [build.ps1](RobotFaceIDF/build.ps1) 第一行的 `export.ps1` 路徑。
2. 建立 WiFi 設定檔：

   ```powershell
   cd RobotFaceIDF
   copy main\wifi_config.example.h main\wifi_config.h
   ```

   填入 `WIFI_SSID`、`WIFI_PASS`，和伺服器啟動時印出的 `SERVER_URL`。
   這個檔案已列在 `.gitignore`，不會被提交。`SERVER_URL` 留空時，問答改用序列埠鍵盤模擬。

### 筆電伺服器環境

| 項目 | 說明 |
| --- | --- |
| Python | 3.10 以上（開發時用 3.11） |
| Ollama | 本機跑語言模型，預設 `qwen2.5:1.5b` |
| 網路 | edge-tts 需要連網；第一次執行會從 Hugging Face 下載 Whisper 模型 |

```powershell
cd server
python -m venv .venv
.venv\Scripts\Activate.ps1
pip install -r requirements.txt

# 安裝 Ollama（https://ollama.com/download）後下載模型
ollama pull qwen2.5:1.5b
```

只想測連線時，`pip install websockets numpy` 就能跑測試模式，不用裝 Ollama。

## 執行

1. **啟動伺服器**（筆電和 ESP32 要在同一個區網）：

   ```powershell
   cd server
   .venv\Scripts\Activate.ps1
   python server.py          # 正式模式：faster-whisper → Ollama → edge-tts
   python server.py --mock   # 測試模式：不跑模型，固定回覆 + 嗶聲
   ```

   啟動後會印出 `#define SERVER_URL "ws://<筆電IP>:8765"`，把這行貼進 `wifi_config.h`。
   第一次出現 Windows 防火牆提示時，要允許 Python 在私人網路連線。

   | 參數 | 預設 | 說明 |
   | --- | --- | --- |
   | `--port` | 8765 | WebSocket 埠 |
   | `--whisper` | small | Whisper 模型（tiny / base / small / medium） |
   | `--model` | qwen2.5:1.5b | Ollama 模型 |
   | `--voice` | zh-TW-HsiaoChenNeural | edge-tts 聲音 |

2. **編譯燒錄韌體**（USB 接上開發板）：

   ```powershell
   cd RobotFaceIDF
   .\build.ps1 build                    # 編譯
   .\build.ps1 -p COM5 flash monitor    # 燒錄並開序列埠，COM5 換成實際的埠
   ```

   `build.ps1` 會先載入 ESP-IDF 環境，再把參數交給 `idf.py`。`Ctrl+]` 離開 monitor。

3. **使用**：開機動畫結束後進入待機（藍燈）。說喚醒詞或按 BOOT 鍵開始聆聽（綠燈），接著說本機指令或問問題。

## 狀態機

主程式是 GRAFCET 狀態機（[robot.h](RobotFaceIDF/main/robot.h)）。所有輸入都轉成事件送進佇列，每個步驟進入時執行一次動作（換表情、亮燈、開計時器）。

```mermaid
stateDiagram-v2
    [*] --> S0_INIT
    S0_INIT --> S1_IDLE : DONE（開機動畫 1.5 秒）

    S1_IDLE --> S2_LISTEN : WAKE
    S1_IDLE --> S8_TOUCH : TOUCH
    S1_IDLE --> S7_OFFLINE : WIFI_DOWN
    S1_IDLE --> S3_LOCAL_ACT : WIFI_UP（歡呼）

    S2_LISTEN --> S3_LOCAL_ACT : CMD_HIT
    S2_LISTEN --> S4_UPLOAD : CMD_MISS 且有網路
    S2_LISTEN --> S7_OFFLINE : CMD_MISS 且離線
    S2_LISTEN --> S1_IDLE : TIMEOUT（6 秒沒開口）

    S3_LOCAL_ACT --> S2_LISTEN : DONE 且對話中
    S3_LOCAL_ACT --> S1_IDLE : DONE（睡覺 / 歡呼 / 非對話）

    S4_UPLOAD --> S5_WAIT_REPLY : UPLOAD_DONE
    S4_UPLOAD --> S7_OFFLINE : TIMEOUT 8 秒 / WIFI_DOWN

    S5_WAIT_REPLY --> S6_SPEAK : REPLY_OK
    S5_WAIT_REPLY --> S3_LOCAL_ACT : NOSPEECH（困惑）
    S5_WAIT_REPLY --> S7_OFFLINE : TIMEOUT 10 秒 / WIFI_DOWN

    S6_SPEAK --> S2_LISTEN : TTS_END 且對話中
    S6_SPEAK --> S1_IDLE : TTS_END
    S6_SPEAK --> S7_OFFLINE : WIFI_DOWN

    S7_OFFLINE --> S1_IDLE : DONE（2.5 秒）
    S7_OFFLINE --> S3_LOCAL_ACT : WIFI_UP（歡呼）

    S8_TOUCH --> S8_TOUCH : TOUCH（未生氣時，累計次數）
    S8_TOUCH --> S1_IDLE : DONE
```

**隨時喚醒**：除了 S0 和 S2，任何步驟收到 `WAKE` 都直接進 S2_LISTEN（圖中省略這些邊）。離開問答（S4–S6）時會取消這輪 WebSocket 並停止播放。

### 步驟一覽

| 步驟 | 表情 / 燈號 | 進入時做什麼 |
| --- | --- | --- |
| S0_INIT | 驚訝 → 待機 | 開機音效 |
| S1_IDLE | 待機（藍）；離線（紅）；睡覺（藍） | 結束對話模式；閒置 60 秒自動睡覺 |
| S2_LISTEN | 聆聽（綠） | 叮咚提示、開始指令辨識與錄音，6 秒逾時；睡覺中先驚訝 0.7 秒 |
| S3_LOCAL_ACT | 依指令 | 執行本機指令（見下表） |
| S4_UPLOAD | 思考（黃） | 上傳錄音給筆電，8 秒逾時；沒設伺服器則模擬 |
| S5_WAIT_REPLY | 思考（黃） | 等筆電回覆，10 秒逾時 |
| S6_SPEAK | 依 `reply.emotion`（藍） | 播放 TTS，30 秒保險逾時 |
| S7_OFFLINE | 離線（紅） | 離線音效，2.5 秒後回待機 |
| S8_TOUCH | 開心；睡覺中被摸 → 驚訝 → 開心；4 秒內摸 4 下 → 生氣 | 摸頭反應 |

### 事件來源

| 事件 | 來源 |
| --- | --- |
| `WAKE` | 喚醒詞（[sr.h](RobotFaceIDF/main/sr.h)）、BOOT 鍵 |
| `CMD_HIT` / `CMD_MISS` | MultiNet 指令辨識：命中本機指令 / 有說話但沒命中 |
| `UPLOAD_DONE` / `REPLY_OK` / `NOSPEECH` / `TTS_END` | WebSocket 問答（[ws.h](RobotFaceIDF/main/ws.h)） |
| `WIFI_UP` / `WIFI_DOWN` | 網路狀態（[net.h](RobotFaceIDF/main/net.h)） |
| `TOUCH` | 觸控螢幕 |
| `TIMEOUT` / `DONE` | 步驟內計時器（不經佇列，換步驟即作廢） |

語音事件帶有聆聽編號，上一次聆聽遲到的結果會被丟棄。

**對話模式**：進入 S2 後開啟，本機指令演完或回答講完會自動再聆聽，直到 6 秒沒開口、進入待機或離線才結束。

## 本機指令

| 說 | 反應 |
| --- | --- |
| 開心一點 | 開心 |
| 生氣 | 生氣 |
| 睡覺 | 睡覺（不接著聆聽） |
| 起床 | 驚訝 → 待機 |
| 大聲一點 / 小聲一點 | 音量 ±2（0–10，預設 0 靜音），興奮 / 害羞 |
| 安靜 | 音量 0，害羞 |
| 現在幾點 | 說話 + 顯示時間 4 秒 |

喚醒詞與指令拼音在 [sr.h](RobotFaceIDF/main/sr.h) 修改。

## 網路與問答

### 網路模式（[net.h](RobotFaceIDF/main/net.h)）

| 模式 | 條件 | 行為 |
| --- | --- | --- |
| 常駐 | `WIFI_ENABLE 1` 且有 SSID | 一直連線；有 `SERVER_URL` 時「網路正常」= WiFi 且 WebSocket 都連上 |
| 只校時 | 另設 `WIFI_KEEP_ON 0` | 校時完成或 20 秒連不上就關 WiFi（USB 供電不穩時用） |
| 模擬 | `WIFI_ENABLE 0` 或沒填 SSID | 不開 WiFi，網路通斷由 `n` 鍵切換 |

常駐模式下，開機 15 秒內、或斷線不滿 3 秒，都不算離線，避免閃出離線臉。

### WebSocket 協定（16 kHz / 16-bit / 單聲道 PCM）

```mermaid
sequenceDiagram
    participant E as ESP32
    participant S as 筆電 server.py
    E->>S: listen_start {id}
    E->>S: 錄音 PCM（二進位）
    E->>S: listen_end {id}
    Note over E: UPLOAD_DONE → S5
    S->>E: stt {text, id}（空白 = 沒聽到 → NOSPEECH）
    S->>E: reply {text, emotion, id}
    Note over E: REPLY_OK → S6
    S->>E: TTS PCM（二進位，邊合成邊送）
    S->>E: tts_end {id}
    Note over E: 喇叭播完 → TTS_END
```

ESP32 逾時或離開問答時送 `cancel {id}`；伺服器出錯回 `error {message, id}`，視同 `NOSPEECH`。伺服器保留每條連線最近 5 輪對話當記憶，LLM 串流輸出後逐句送 TTS 以降低延遲。

## 序列埠除錯（115200）

UART 孔與 USB 孔都能用。沒有硬體或伺服器時可用鍵盤模擬事件：

| 鍵 | 作用 | 鍵 | 作用 |
| --- | --- | --- | --- |
| `w` | 喚醒 | `t` | 摸頭 |
| `k` | 本機指令命中（輪流） | `n` | 網路通 / 斷 |
| `u` | 指令沒命中 → 上傳 | `v` | 顯示音量 |
| `y` | 筆電回覆（emotion 輪流） | `p` | 試聽提示音 |
| `g` | 聽不懂（STT 空白） | `m` | 記憶體用量 |
| `x` | 逾時 | `d` | 表情輪播 |
| `1`–`9` `a` `b` `c` | 直接顯示表情 | `?` | 說明 |

## 程式結構

| 檔案 | 內容 |
| --- | --- |
| [main.cpp](RobotFaceIDF/main/main.cpp) | 初始化、主迴圈、BOOT 鍵與觸控輪詢、畫面更新 |
| [robot.h](RobotFaceIDF/main/robot.h) | 狀態機、本機指令、摸頭、狀態燈 |
| [sr.h](RobotFaceIDF/main/sr.h) | 麥克風、MultiNet 喚醒詞與指令辨識、錄音 |
| [ws.h](RobotFaceIDF/main/ws.h) | WebSocket 問答 |
| [net.h](RobotFaceIDF/main/net.h) | WiFi 狀態、SNTP 校時（UTC+8） |
| [speaker.h](RobotFaceIDF/main/speaker.h) | 喇叭：提示音、PCM 串流 |
| [face.h](RobotFaceIDF/main/face.h) / [overlay.h](RobotFaceIDF/main/overlay.h) / [lcd.h](RobotFaceIDF/main/lcd.h) | 表情引擎、時間與音量疊圖、螢幕與觸控驅動 |
| [console.h](RobotFaceIDF/main/console.h) / [dualserial.h](RobotFaceIDF/main/dualserial.h) | 序列埠指令、雙埠輸出 |
| [commands.h](RobotFaceIDF/main/commands.h) | 指令編號 |
| [server/server.py](server/server.py) | 筆電端 STT → LLM → TTS |
