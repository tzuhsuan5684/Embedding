# RobotFace 桌面語音機器人

ESP32-S3 桌面機器人：說喚醒詞（或按 BOOT 鍵）後聽指令，本機能辨識的指令直接演表情，其餘的話上傳筆電，由筆電做語音轉文字 → 小語言模型 → 文字轉語音，再把回答和語音傳回來播放。

```
RobotFaceIDF/   ESP32-S3 韌體（ESP-IDF + arduino-esp32 + esp-sr）
server/         筆電端問答伺服器（Python, WebSocket）
```

待辦與擴充規劃、Mac / Windows 共同開發規則見 [docs/ROADMAP.md](docs/ROADMAP.md)。

## 硬體

| 元件 | 用途 |
| --- | --- |
| ESP32-S3-DevKitC-1 (N16R8) | 主控 |
| 240×240 LCD + CST816S 觸控 | 表情、摸頭 |
| INMP441 麥克風（I2S0, 16 kHz） | 喚醒詞、指令辨識、錄音 |
| MAX98357A 喇叭（I2S1） | 提示音、TTS 語音 |
| 板載 RGB 燈（GPIO48） | 狀態燈（螢幕外圈光環同色） |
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

**macOS / Linux**：

```bash
brew install cmake ninja dfu-util ccache
mkdir -p ~/esp && cd ~/esp
git clone -b v5.5.5 --recursive --depth 1 --shallow-submodules https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32s3
```

之後用 [build.sh](RobotFaceIDF/build.sh) 取代 `build.ps1`（例如 `./build.sh build`、`./build.sh -p /dev/cu.usbmodem1101 flash monitor`）。ESP-IDF 裝在別處時設定 `IDF_PATH`。伺服器的 venv 用 `source .venv/bin/activate` 啟用。

### 筆電伺服器環境

| 項目 | 說明 |
| --- | --- |
| Python | 3.10 以上（開發時用 3.11） |
| Ollama | 本機跑語言模型，預設 `qwen3:4b`（電腦較慢可用 `qwen2.5:1.5b`） |
| 網路 | edge-tts 需要連網；第一次執行會從 Hugging Face 下載 Whisper 模型 |

```powershell
cd server
python -m venv .venv
.venv\Scripts\Activate.ps1
pip install -r requirements.txt

# 安裝 Ollama（https://ollama.com/download）後下載模型
ollama pull qwen3:4b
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
   | `--model` | qwen3:4b | Ollama 模型 |
   | `--persona` | persona.md | 角色設定檔（角色描述＋示範對話，改完重開伺服器生效） |
   | `--city` `--lat` `--lon` | 中壢 | 天氣的地點（Open-Meteo，免費、不用金鑰） |
   | `--web-port` | 8080 | 作息設定網頁的埠（0 = 不開） |
   | `--web-host` | 0.0.0.0 | 同一個 WiFi 的手機都能開設定網頁；改成 `127.0.0.1` 就只有筆電能開 |
   | `--save-audio` | 不存 | 存下板子上傳的每段錄音到 `server/recordings/`（wav＋`index.csv` 記錄聽到什麼、回了什麼、音量），除錯用；會錄到所有人說的話，已 gitignore |
   | `--save-audio-mb` | 200 | 錄音資料夾上限，超過從最舊的刪；硬碟剩不到 1 GB 自動暫停存檔 |
   | `--voice` | zh-TW-HsiaoChenNeural | edge-tts 聲音 |

   **不接板子測伺服器**：另開一個視窗執行 `python test_client.py "今天天氣怎麼樣"`，它會假裝成 ESP32 送出語音，印出聽到的文字和回答（`--save reply.wav` 可存下回答語音；不加句子 = 互動模式）。

2. **編譯燒錄韌體**（USB 接上開發板）：

   ```powershell
   cd RobotFaceIDF
   .\build.ps1 build                    # 編譯
   .\build.ps1 -p COM5 flash monitor    # 燒錄並開序列埠，COM5 換成實際的埠
   ```

   `build.ps1` 會先載入 ESP-IDF 環境，再把參數交給 `idf.py`。`Ctrl+]` 離開 monitor。

3. **使用**：開機動畫結束後進入待機（藍燈）。說喚醒詞「**咪奇咪奇**」或按 BOOT 鍵開始聆聽（綠燈），接著說本機指令或問問題。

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
| S1_IDLE | 待機（藍）；離線（紅）；睡覺（暗藍） | 結束對話模式；閒置 60 秒自動睡覺，3 分鐘關螢幕 |
| S2_LISTEN | 聆聽（綠） | 叮咚提示、開始指令辨識與錄音，6 秒逾時；睡覺中先驚訝 0.7 秒 |
| S3_LOCAL_ACT | 依指令 | 執行本機指令（見下表） |
| S4_UPLOAD | 思考（黃） | 上傳錄音給筆電，8 秒逾時；沒設伺服器則模擬 |
| S5_WAIT_REPLY | 思考（黃） | 等筆電回覆，10 秒逾時 |
| S6_SPEAK | 依 `reply.emotion`（藍），嘴巴跟著語音開合 | 播放 TTS，30 秒保險逾時 |
| S7_OFFLINE | 離線（紅） | 離線音效，2.5 秒後回待機 |
| S8_TOUCH | 開心；睡覺中被摸 → 驚訝 → 開心；4 秒內摸 4 下 → 生氣 | 摸頭反應 |

### 事件來源

| 事件 | 來源 |
| --- | --- |
| `WAKE` | 喚醒詞（[sr.h](RobotFaceIDF/main/sr.h)）、BOOT 鍵 |
| `CMD_HIT` / `CMD_MISS` | MultiNet 指令辨識：命中本機指令 / 有說話但沒命中 |
| `UPLOAD_DONE` / `REPLY_OK` / `NOSPEECH` / `TTS_END` | WebSocket 問答（[ws.h](RobotFaceIDF/main/ws.h)） |
| `WIFI_UP` / `WIFI_DOWN` | 網路狀態（[net.h](RobotFaceIDF/main/net.h)） |
| `TOUCH` | 觸控螢幕點一下 |
| `VOL_UP` / `VOL_DOWN` | 觸控螢幕上滑 / 下滑（任何步驟都能調音量 ±1，不換步驟） |
| `TIMEOUT` / `DONE` | 步驟內計時器（不經佇列，換步驟即作廢） |

語音事件帶有聆聽編號，上一次聆聽遲到的結果會被丟棄。

**狀態燈**：板載 RGB 燈和螢幕最外圈的光環同色：藍 = 待機 / 說話、暗藍 = 睡覺、綠 = 聆聽、黃 = 思考、紅 = 離線。

**睡眠**：閒置 60 秒換睡覺表情，閒置 3 分鐘關螢幕（背光與狀態燈關閉，麥克風照常聽喚醒詞）。摸螢幕、說喚醒詞、按 BOOT 鍵、上下滑都會叫醒；網路通斷不會。真正斷電要用電源開關。

**對話模式**：進入 S2 後開啟，本機指令演完或回答講完會自動再聆聽，直到 6 秒沒開口、進入待機或離線才結束。

## 本機指令

| 說 | 反應 |
| --- | --- |
| 開心一點 | 開心 |
| 生氣 | 生氣 |
| 睡覺 | 睡覺（不接著聆聽） |
| 起床 | 驚訝 → 待機 |
| 大聲一點 / 小聲一點 | 音量 ±2（0–10，第一次開機 5，之後記住上次設定），興奮 / 害羞 |
| 安靜 | 音量 0，害羞 |
| 現在幾點 | 有連筆電：筆電用語音念出時間，螢幕同時顯示；離線：只顯示時間 |
| 計時一分鐘 / 三分鐘 / 五分鐘 | 開始計時：待機時外圈變橘色並隨剩餘時間縮短，時間到響鈴＋興奮表情 |
| 取消計時 / 停止計時 | 取消計時 |

### 筆電端的功能（[server/skills.py](server/skills.py)，有連筆電才有）

| 說 | 反應 |
| --- | --- |
| 計時十秒、計時一分半、倒數二十分鐘… | 任意長度的計時（最多 99 分鐘）；「取消計時」也可以 |
| 現在幾點 | 念出時間（固定句子，不經過語言模型） |
| 我叫小明 / 我喜歡貓 | 記住名字和喜好（存在 `server/memory.json`，重開也記得，已 gitignore）；之後會叫你的名字 |
| 我是誰 / 你記得我嗎 | 說出記住的名字 |
| 今天天氣怎樣 / 明天要帶傘嗎 | 查 Open-Meteo 的即時天氣後回答（地點用 `--city --lat --lon` 設定） |
| 我好累 / 我好難過 | 溫柔表情（暖色眼睛＋腮紅、慢慢輕晃）安慰你 |
| 你好可愛 | 害羞表情（腮紅） |

想讓它忘記名字：說「忘記我的名字」，或刪掉 `server/memory.json`。

### 作息設定網頁與主動提醒（[server/schedule.py](server/schedule.py)、[server/webui.py](server/webui.py)）

伺服器啟動時會印出設定網頁的網址（例如 `http://192.168.10.59:8080`）。**手機連同一個 WiFi** 就能用瀏覽器打開（筆電本機也可以開 http://localhost:8080），可以設定：

網頁分成四個分頁：

| 分頁 | 放什麼 | 時間到時咪奇會主動說 |
| --- | --- | --- |
| 📅 行事曆 | 只有某一天的事（考試、demo、看醫生）：月曆上點日期新增 | 和行程一樣依各自的提前時間提醒 |
| 🔁 每週固定 | 每週重複的**行程**（上課、社團）和**定時提醒**（吃藥、喝水） | 行程：每一筆自己選提前多久（前一天／2 小時／1 小時／30／15／10／5 分／準時，可複選）；定時提醒：準時說「吃藥時間到囉！記得吃早餐後的藥喔。」 |
| 🌿 健康小提醒 | 坐直、起來走一走、喝水、讓眼睛休息（預設關閉），也可以自訂 | 設定的時段內每隔 N 分鐘說一次，每次說法不同；板子在忙就略過 |
| ⏰ 起床・個人 | 星期一到日各自的起床時間、名字 | 早安播報：日期、今天天氣、今天行程、今天有幾個提醒 |

同一時間有好幾則時只講一則：有行程或定時提醒就不講健康小提醒，健康小提醒撞在一起只講間隔最長的那則。
「行程」等 edge-tts 會念錯的破音字，在 `server.py` 的 `PRONOUNCE` 換成同音字再合成（顯示的文字不變）。

- 每一筆都有「▶ 試播」按鈕，可以立刻讓板子講出來（錄 demo 影片不用等時間到）。
- 板子只在待機（含睡覺、關螢幕）或被摸頭時接受提醒；正在對話就每 10 秒再試，最多等 10 分鐘（健康小提醒只等 2 分鐘）。
- 也可以用問的：「今天有什麼行程」「明天有課嗎」「今天要提醒我什麼」。
- 設定存在 `server/schedule.json`（已 gitignore）。同一個 WiFi 的人都能打開網頁、修改設定；不想這樣就加 `--web-host 127.0.0.1`（只有筆電能開）。
- 筆電的 IP 換網路就會變，網址以伺服器啟動時印出的為準。Windows 第一次啟動時防火牆會跳出詢問，要按「允許」（私人網路）手機才連得到。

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

伺服器有提醒要講時送 `announce {id}`，板子待機時回 `announce_ok {id}`，之後照一般回覆送 `reply` → 語音 → `tts_end`。ESP32 也可以不錄音、直接送 `text {text, id}`（本機指令「現在幾點」用）；伺服器要計時時在 `reply` 之前送 `timer {seconds, id}`（0 = 取消）。ESP32 逾時或離開問答時送 `cancel {id}`；伺服器出錯回 `error {message, id}`，視同 `NOSPEECH`。伺服器保留每條連線最近 5 輪對話當記憶，LLM 串流輸出後逐句送 TTS 以降低延遲。

## 序列埠除錯（115200）

UART 孔與 USB 孔都能用。沒有硬體或伺服器時可用鍵盤模擬事件：

| 鍵 | 作用 | 鍵 | 作用 |
| --- | --- | --- | --- |
| `w` | 喚醒 | `t` | 摸頭 |
| `+` / `-` | 上滑 / 下滑（音量 ±1） | | |
| `k` | 本機指令命中（輪流） | `n` | 網路通 / 斷 |
| `u` | 指令沒命中 → 上傳 | `v` | 顯示音量 |
| `y` | 筆電回覆（emotion 輪流） | `p` | 試聽提示音 |
| `g` | 聽不懂（STT 空白） | `m` | 記憶體用量 |
| `x` | 逾時 | `d` | 表情輪播 |
| `1`–`9` `a` `b` `c` | 直接顯示表情 | `?` | 說明 |
| `P` | 各模組平均耗時（[prof.h](RobotFaceIDF/main/prof.h)，印完歸零） | `L` | 記錄 6 秒播放音量與嘴型 |
| `r` | 計時 10 秒 | | |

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
| [prof.h](RobotFaceIDF/main/prof.h) | 效能量測（esp_timer 累計各模組耗時） |
| [server/server.py](server/server.py) | 筆電端 STT → LLM → TTS |
| [server/reply.py](server/reply.py) | 語言模型回覆的串流解析、切句、刪括號旁白 |
| [server/audio.py](server/audio.py) | 音量計算、TTS 響度正規化、`--save-audio` 錄音存檔 |
| [server/skills.py](server/skills.py) | 計時、報時、天氣、記住名字和喜好、查行程 |
| [server/schedule.py](server/schedule.py) | 作息表：起床早安、課表、吃藥提醒、單次行程，時間到主動提醒 |
| [server/webui.py](server/webui.py) / [server/web/index.html](server/web/index.html) | 作息設定網頁 |
| [server/persona.md](server/persona.md) | 角色設定與示範對話 |
| [server/test_client.py](server/test_client.py) | 不用板子測伺服器（`--text` 直接送文字） |
| [experiments/](experiments/README.md) | 實機整合測試的程式、數據與結果（喚醒、指令、延遲、打斷、斷線、效能） |
