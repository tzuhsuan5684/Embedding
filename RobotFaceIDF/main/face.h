// face.h - Grok bot 風格眼睛表情引擎（F4）。純 C++，不依賴 Arduino。
//
// 參考 grokbots.ai/studio 的臉部做法（只取「眼睛怎麼畫」的幾何概念，自行實作）：
//   * 每隻眼睛只是一個膠囊（圓角 = 短邊的一半）：寬 w、高 h（單位 = 臉半徑的比例）+ 傾斜角 tilt。
//   * 兩隻眼睛畫在一顆球面上，用 yaw / pitch / roll 轉動整張臉，split 是兩眼在球面上的角距。
//     轉到側邊時眼睛會被擠扁，這就是「圓圓的、有立體感」的來源。
//   * 表情只靠 寬/高/傾斜/視角 組合；所有參數用彈簧追目標，切換時有 Q 彈過衝。
//
// 用法：
//   FaceEngine face; face.begin();
//   face.set(FACE_HAPPY);               // 切表情
//   face.update(dt); face.prepare();    // 每幀呼叫一次；rowLo()~rowHi() = 這幀有東西的列
//   face.raster(band, by0, rows);       // 再對每條帶狀緩衝（寬 FACE_RW、已清黑）畫一次
//   face.setMouth(true, level);         // 說話時顯示嘴巴，level = 播放音量 0..1（負值 = 假節奏）；false = 收起
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum Face { FACE_IDLE, FACE_LISTEN, FACE_THINK, FACE_SPEAK, FACE_HAPPY,
            FACE_ANGRY, FACE_SLEEP, FACE_OFFLINE,
            FACE_SURPRISE, FACE_EXCITED, FACE_CONFUSED, FACE_SHY, FACE_CARING, FACE_COUNT };

// 螢幕 240x240 圓形；眼睛只會出現在這個矩形內，只重畫/傳輸這塊以節省 SPI 時間
#define FACE_RX0 16
#define FACE_RY0 28
#define FACE_RW  208
#define FACE_RH  184

class FaceEngine {
public:
  void begin() {
    seed_ = 0x1234567u;
    set(FACE_IDLE);
    for (int i = 0; i < PN; i++) { x_[i] = tgt_[i]; v_[i] = 0; }
    for (int i = 0; i < 3; i++) col_[i] = colT_[i];
    nextBlink_ = 2.0f;
  }

  void set(Face f) {
    if (f >= FACE_COUNT) return;
    const Expr &e = expr(f);
    for (int i = 0; i < PN; i++) tgt_[i] = e.p[i];
    for (int i = 0; i < 3; i++) colT_[i] = e.col[i];
    lookAmp_ = e.look;
    canBlink_ = e.blink;
    breath_ = e.breath;
    if (f != face_) {            // 切換時給一個擠壓 → 彈開的衝擊
      tSet_ = time_; if (f != FACE_SLEEP) kickT_ = 0;
      v_[PH0] -= 0.5f; v_[PH1] -= 0.5f; v_[PW0] += 0.3f; v_[PW1] += 0.3f;
    }
    face_ = f;
  }

  // 說話時的音量 0..1（之後可接喇叭播放的振幅）；負值 = 用內建假節奏
  void setSpeakLevel(float lv) { speakLevel_ = lv; }

  // 嘴巴：on = 顯示（說話中），level = 張開程度 0..1，負值 = 用內建假節奏（例如靜音時）
  float mouthOpen() const { return mouthOn_ ? mouth_ : 0.0f; }   // 目前嘴巴張開程度（prof.h 量嘴型同步用）
  void setMouth(bool on, float level) {
    if (on && !mouthOn_) mouth_ = 0;         // 每次開口都從閉著開始
    mouthOn_ = on;
    mouthLv_ = level;
  }

  void update(float dt) {
    if (dt > 0.1f) dt = 0.1f;
    float rest = dt;
    while (rest > 0) {                       // 子步進，彈簧才穩定
      float s = rest > 0.008f ? 0.008f : rest;
      for (int i = 0; i < PN; i++) {
        float a = K * (tgt_[i] - x_[i]) - C * v_[i];
        v_[i] += a * s;
        x_[i] += v_[i] * s;
      }
      rest -= s;
    }
    time_ += dt;
    if (mouthOn_) {                          // 張嘴快、閉嘴慢，看起來比較像在講話
      float tgt = mouthLv_ >= 0 ? mouthLv_
                : 0.45f + 0.45f * sinf(time_ * 11.0f) * (0.6f + 0.4f * sinf(time_ * 3.1f));
      tgt = tgt < 0 ? 0 : (tgt > 1 ? 1 : tgt);
      float km = dt * (tgt > mouth_ ? 30.0f : 12.0f); if (km > 1) km = 1;
      mouth_ += (tgt - mouth_) * km;
    }
    if (kickT_ >= 0) { kickT_ += dt; if (kickT_ > 0.35f) kickT_ = -1; }
    float k = dt * 8; if (k > 1) k = 1;
    for (int i = 0; i < 3; i++) col_[i] += (colT_[i] - col_[i]) * k;
    float bt = (face_ == FACE_SHY || face_ == FACE_CARING) ? 1.0f : 0.0f;   // 害羞、溫柔：臉頰泛紅
    blush_ += (bt - blush_) * (dt * 4 > 1 ? 1 : dt * 4);

    // 眼神飄移（角度）
    lookTimer_ -= dt;
    if (lookTimer_ <= 0) {
      lookTx_ = (rnd() - 0.5f) * 2 * 10;
      lookTy_ = (rnd() - 0.5f) * 2 * 6;
      lookTimer_ = 1.2f + rnd() * 2.8f;
    }
    float kl = dt * 10; if (kl > 1) kl = 1;
    lookX_ += (lookTx_ * lookAmp_ - lookX_) * kl;
    lookY_ += (lookTy_ * lookAmp_ - lookY_) * kl;

    // 待機小動作：只在待機時隨機演出（眨單眼、微笑瞇眼、歪頭、彈跳、東張西望、睜大、打瞌睡、搖頭）
    if (face_ == FACE_IDLE) {
      if (gestT_ >= 0) {
        gestT_ += dt;
        if (gestT_ > gestDur_) { gestT_ = -1; nextGest_ = 3.0f + rnd() * 4.0f; }
      } else {
        nextGest_ -= dt;
        if (nextGest_ <= 0) startGesture();
      }
    } else { gestT_ = -1; nextGest_ = 2.5f; }

    // 眨眼（偶爾連眨兩下）
    if (blinkT_ >= 0) {
      blinkT_ += dt;
      if (blinkT_ > kBlinkDur) {
        blinkT_ = -1;
        if (doubleBlink_) { doubleBlink_ = false; nextBlink_ = 0.08f; }
        else nextBlink_ = 2.0f + rnd() * 3.5f;
      }
    } else if (canBlink_) {
      nextBlink_ -= dt;
      if (nextBlink_ <= 0) { blinkT_ = 0; doubleBlink_ = rnd() < 0.2f; }
    }
  }

  // 每幀先 prepare() 算好眼睛位置與這幀用到的列範圍，再對每一條帶狀緩衝呼叫 raster()。
  void prepare() {
    eyeN_ = 0;
    dotsOn_ = false;
    blushN_ = 0;
    rowLo_ = FACE_RH; rowHi_ = -1;
    uint16_t v = rgb565((uint8_t)col_[0], (uint8_t)col_[1], (uint8_t)col_[2]);
    full_ = (v >> 8) | (v << 8);

    float blink = 0;
    if (blinkT_ >= 0 && canBlink_) blink = sinf(3.14159265f * blinkT_ / kBlinkDur);
    float hMul = 1 + breath_ * sinf(time_ * (face_ == FACE_SLEEP ? 1.3f : 2.2f));
    float wMul = 1, tiltAdd = 0;
    if (face_ == FACE_SPEAK) {
      float lv = speakLevel_ >= 0 ? speakLevel_ : 0.65f + 0.35f * sinf(time_ * 2.3f);
      float b = sinf(time_ * 12.5f);
      hMul += 0.13f * lv * b;
      wMul -= 0.06f * lv * b;
      tiltAdd = 3.0f * lv * sinf(time_ * 6.2f);
    }
    hMul *= 1 - 0.93f * blink;

    // 臉的視角 = 表情視角 + 微微飄動 + 眼神
    Gest g = gesture();
    addMotion(g);
    float amp = lookAmp_ > 0.3f ? 1.0f : 0.3f + lookAmp_;
    float yaw   = x_[PYAW]   + g.yaw + lookX_ + amp * (4.0f * sinf(time_ * 0.7f + 0.4f) + 1.6f * sinf(time_ * 1.9f + 2.1f));
    float pitch = x_[PPITCH] + g.pitch + lookY_ + amp * (3.0f * sinf(time_ * 0.6f + 1.3f) + 1.2f * sinf(time_ * 2.3f + 0.7f));
    float roll  = x_[PROLL]  + g.roll + amp * 2.2f * sinf(time_ * 0.8f + 3.2f);

    // --- 把眼睛放到球面上
    const float D2R = 0.01745329f;
    float s[3] = {0, 0, 1}, l[3] = {1, 0, 0}, n[3] = {0, 1, 0};
    rot3(s, l, yaw * D2R);
    rot3(n, s, pitch * D2R);
    rot3(l, n, roll * D2R);
    for (int e = 0; e < 2; e++) {
      float sp = (e == 0 ? -1 : 1) * x_[PSPLIT] * D2R;
      float o[3] = {s[0], s[1], s[2]}, h[3] = {l[0], l[1], l[2]};
      rot3(o, h, sp);
      if (o[2] <= 0.02f) continue;                       // 轉到球背面就不畫
      float cx = 120 + o[0] * kR + g.dx, cy = 120 + o[1] * kR + g.dy;
      float w = x_[e ? PW1 : PW0] * wMul * g.w[e], hh = x_[e ? PH1 : PH0] * hMul * g.h[e];
      float tilt = x_[e ? PT1 : PT0] + (e == 0 ? tiltAdd + g.tilt : -(tiltAdd + g.tilt));
      prepEye(cx, cy, w * kR * kEye, hh * kR * kEye, tilt * D2R, h[0], h[1], n[0], n[1]);
      if (blush_ > 0.03f && blushN_ < 2) {             // 腮紅：眼睛下方偏外側
        float by = cy + 0.5f * hh * kR * kEye + 14, bx = cx + (e == 0 ? -10 : 10);
        blushX_[blushN_] = bx; blushY_[blushN_] = by; blushN_++;
        markRows((int)(by - kBlushR - 2) - FACE_RY0, (int)(by + kBlushR + 2) - FACE_RY0);
      }
    }

    // 嘴巴：臉正前方往下轉 kMouthAng 度，同樣畫在球面上（跟著轉頭、點頭）
    float yawn = yawnAmt();                              // 待機打哈欠：張開圓圓的嘴
    if (mouthOn_ || yawn > 0.05f) {
      float o[3] = {s[0], s[1], s[2]}, v[3] = {n[0], n[1], n[2]};
      rot3(o, v, kMouthAng * D2R);
      if (o[2] > 0.02f) {
        float cx = 120 + o[0] * kR + g.dx, cy = 120 + o[1] * kR + g.dy;
        float mh = mouthOn_ ? kMouthMinH + (kMouthMaxH - kMouthMinH) * mouth_ : kMouthMinH + 0.22f * yawn;
        float mw = mouthOn_ ? kMouthW : kMouthW * (1 - 0.35f * yawn);
        prepEye(cx, cy, mw * kR, mh * kR, 0, l[0], l[1], v[0], v[1]);
      }
    }

    // 思考點點
    float dots = x_[PDOTS]; dots = dots < 0 ? 0 : (dots > 1 ? 1 : dots);
    if (dots > 0.02f) {
      dotsOn_ = true;
      for (int i = 0; i < 3; i++) {
        float ph = sinf(time_ * 4.5f - i * 1.0f);
        dotAmt_[i] = dots * (0.3f + 0.7f * (ph > 0 ? ph : 0));
        dotR_[i] = kDotR[i] * (0.7f + 0.3f * dotAmt_[i]);
      }
      markRows((int)(kDotY[2] - 6 - 3) - FACE_RY0, (int)(kDotY[0] + 6 + 3) - FACE_RY0);
    }
  }

  // 這幀有畫東西的列（相對 FACE_RY0）；lo > hi = 全黑
  int rowLo() const { return rowLo_; }
  int rowHi() const { return rowHi_; }

  // 畫進帶狀緩衝：buf 對應臉框的第 by0 ~ by0+rows-1 列（寬 FACE_RW，呼叫前要先清成黑色）
  void raster(uint16_t *buf, int by0, int rows) {
    fb_ = buf; bandY0_ = by0; bandRows_ = rows;
    for (int i = 0; i < blushN_; i++) drawBlush(blushX_[i], blushY_[i]);   // 先畫腮紅，眼睛蓋在上面
    for (int i = 0; i < eyeN_; i++) drawEye(eyes_[i]);
    if (dotsOn_)
      for (int i = 0; i < 3; i++) drawDot(kDotX[i], kDotY[i], dotR_[i], dotAmt_[i]);
  }

private:
  // 形狀單位：寬高為「臉半徑的比例」；角度為度
  enum { PW0, PH0, PT0, PW1, PH1, PT1, PYAW, PPITCH, PROLL, PSPLIT, PDOTS, PN };
  struct Expr { float p[PN]; uint8_t col[3]; float look; bool blink; float breath; };

  static const Expr &expr(int f) {
    //             左眼 w     h    tilt   右眼 w     h    tilt   yaw pitch roll split dots
    static const Expr t[FACE_COUNT] = {
      /* IDLE   */ {{.186f,.412f,  0, .186f,.412f,  0,   10,   8, -10, 15.5f, 0}, {255,255,255}, 1.0f,  true,  0.03f},
      /* LISTEN */ {{.210f,.440f,  0, .210f,.440f,  0,    4,   5,  -4, 16.0f, 0}, {225,255,235}, 0.25f, true,  0.02f},
      /* THINK  */ {{.240f,.460f, -8, .200f,.380f, -8,   16,  -9, -15, 16.5f, 1}, {255,235,170}, 0.0f,  true,  0.02f},
      /* SPEAK  */ {{.200f,.440f,  0, .200f,.440f,  0,    6,   6,  -4, 16.0f, 0}, {255,255,255}, 0.4f,  true,  0.0f},
      /* HAPPY  */ {{.300f,.150f,-20, .300f,.150f, 20,    5,  10,   0, 17.0f, 0}, {255,250,225}, 0.0f,  false, 0.08f},
      /* ANGRY  */ {{.340f,.150f, 30, .340f,.150f,-30,    3,   7,   0, 17.0f, 0}, {255,130,110}, 0.0f,  false, 0.02f},
      /* SLEEP  */ {{.200f,.110f,  0, .200f,.110f,  0,    6,  -9,  -3, 16.0f, 0}, {160,180,255}, 0.0f,  false, 0.25f},
      /* OFFLINE*/ {{.220f,.400f,-28, .220f,.400f, 28,    3, -13,   0, 16.0f, 0}, {140,140,140}, 0.0f,  false, 0.0f},
      /* SURPRISE*/{{.450f,.470f,  0, .450f,.470f,  0,    3,  -3,   0, 19.0f, 0}, {255,255,255}, 0.0f,  true,  0.03f},
      /* EXCITED*/ {{.400f,.560f,-10, .400f,.560f, 10,    6, -14,   0, 19.5f, 0}, {255,245,200}, 0.3f,  true,  0.05f},
      /* CONFUSED*/{{.200f,.440f,-18, .280f,.170f, 14,  -14,   3,   8, 16.5f, 0}, {255,255,255}, 0.3f,  true,  0.02f},
      /* SHY    */ {{.170f,.300f,  0, .170f,.300f,  0,  -19, -14,  -7, 14.0f, 0}, {255,225,235}, 0.2f,  true,  0.03f},
      /* CARING */ {{.260f,.200f,-12, .260f,.200f, 12,    0,   6,   0, 16.5f, 0}, {255,228,205}, 0.1f,  true,  0.06f},
    };
    return t[f];
  }
  static constexpr float kR = 120.0f;               // 臉半徑（像素）= 螢幕半徑
  static constexpr float kEye = 1.4f;               // 眼睛大小倍率（只放大眼睛，不改兩眼間距）
  static constexpr float K = 220.0f, C = 15.0f;     // 彈簧硬度/阻尼（阻尼比約 0.5 → 微微過衝）
  static constexpr float kBlinkDur = 0.18f;
  static constexpr float kMouthAng = 28.0f;         // 嘴巴在臉中心下方幾度（球面角）
  static constexpr float kMouthW = 0.34f;           // 嘴巴寬（臉半徑比例，約 40 px）
  static constexpr float kMouthMinH = 0.04f, kMouthMaxH = 0.20f;   // 閉嘴（一條線）到張最大

  uint16_t *fb_ = nullptr;
  float x_[PN] = {}, v_[PN] = {}, tgt_[PN] = {};
  float col_[3] = {255,255,255}, colT_[3] = {255,255,255};
  Face face_ = FACE_COUNT;
  float lookAmp_ = 1, lookX_ = 0, lookY_ = 0, lookTx_ = 0, lookTy_ = 0, lookTimer_ = 1;
  float breath_ = 0.03f, time_ = 0, speakLevel_ = -1;
  bool mouthOn_ = false;
  float mouth_ = 0, mouthLv_ = -1;
  float blinkT_ = -1, nextBlink_ = 2;
  bool canBlink_ = true, doubleBlink_ = false;
  uint32_t seed_ = 1;

  float rnd() { seed_ ^= seed_ << 13; seed_ ^= seed_ >> 17; seed_ ^= seed_ << 5; return (seed_ & 0xFFFFFF) / 16777216.0f; }

  // ---- 待機小動作 ----
  enum { G_WINK, G_SMILE, G_TILT, G_HOP, G_LOOK, G_WIDEN, G_DROWSY, G_SHAKE, G_YAWN, G_COUNT };
  int gestType_ = 0, gestLast_ = -1, gestDir_ = 1;
  float gestT_ = -1, gestDur_ = 1, nextGest_ = 3;

  void startGesture() {
    int t;
    do { t = (int)(rnd() * (int)G_COUNT); if (t >= G_COUNT) t = G_COUNT - 1; } while (t == gestLast_);
    gestLast_ = gestType_ = t;
    gestDir_ = rnd() < 0.5f ? -1 : 1;
    static const float dur[G_COUNT] = {0.45f, 1.5f, 1.9f, 0.7f, 2.6f, 1.0f, 2.4f, 0.8f, 2.4f};
    gestDur_ = dur[t];
    gestT_ = 0;
  }
  // 目前小動作對 視角(度)、兩眼寬高倍率、傾斜(度, 左眼為正右眼取反) 的影響
  struct Gest { float yaw, pitch, roll, w[2], h[2], tilt, dx, dy; };
  Gest gesture() const {
    Gest g = {0, 0, 0, {1, 1}, {1, 1}, 0, 0, 0};
    if (gestT_ < 0) return g;
    float u = gestT_ / gestDur_;                      // 0..1
    float s = sinf(3.14159265f * u); float env = s * s;   // 平滑進出
    float d = (float)gestDir_;
    switch (gestType_) {
      case G_WINK:   g.h[gestDir_ > 0] = 1 - 0.92f * env; g.tilt = 4 * env; break;                // 眨單眼
      case G_SMILE:  g.tilt = -15 * env; g.h[0] = g.h[1] = 1 - 0.40f * env; g.w[0] = g.w[1] = 1 + 0.18f * env; g.pitch = 3 * env; break; // 微笑瞇眼
      case G_TILT:   g.roll = 15 * env * d; g.yaw = 6 * env * d; g.pitch = 2 * env; break;        // 歪頭
      case G_HOP:    g.pitch = 11 * sinf(6.2831853f * u * 2) * (1 - u); g.h[0] = g.h[1] = 1 + 0.06f * sinf(6.2831853f * u * 2); break; // 彈跳
      case G_LOOK:   g.yaw = 24 * sinf(6.2831853f * u) * d * (s > 0.15f ? 1.0f : s / 0.15f); g.pitch = -2 * env; break; // 東張西望
      case G_WIDEN:  g.w[0] = g.w[1] = 1 + 0.2f * env; g.h[0] = g.h[1] = 1 + 0.2f * env; g.pitch = -4 * env; break;    // 睜大
      case G_DROWSY: g.h[0] = g.h[1] = 1 - 0.55f * env; g.pitch = -7 * env; break;               // 打瞌睡
      case G_SHAKE:  g.yaw = 9 * sinf(6.2831853f * u * 3) * (1 - u); g.roll = 3 * sinf(6.2831853f * u * 3) * (1 - u); break; // 搖頭
      case G_YAWN:   g.h[0] = g.h[1] = 1 - 0.75f * env; g.pitch = -8 * env; g.roll = 4 * env * d; break;   // 打哈欠（嘴巴在 prepare 畫）
    }
    return g;
  }

  // ---- 各表情的專屬動作（持續進行）+ 切換表情時的小跳 ----
  static float pulse(float x, float k) { float s = sinf(x); return s > 0 ? powf(s, k) : 0; }
  void addMotion(Gest &g) const {
    float t = time_, ts = time_ - tSet_;
    const float PI_ = 3.14159265f;
    switch (face_) {
      case FACE_LISTEN:   // 專心聽：偶爾點頭「嗯嗯」，身體微微前傾
        g.pitch -= 7 * pulse(t * 2.0f, 8); g.roll += 3 * sinf(t * 0.8f); break;
      case FACE_THINK:    // 思考：視線慢慢左右上下搜尋
        g.yaw += 9 * sinf(t * 0.9f); g.pitch += 3 * sinf(t * 1.7f); g.roll += 4 * sinf(t * 0.9f + 1); break;
      case FACE_SPEAK:    // 說話：跟著節奏點頭搖擺
        g.dy += 2.5f * sinf(t * 12.5f); g.pitch += 3 * sinf(t * 6.2f); g.roll += 3 * sinf(t * 2.4f); break;
      case FACE_HAPPY:    // 開心：連續蹦跳加左右扭動
        g.dy -= 10 * fabsf(sinf(t * 5.7f)); g.roll += 7 * sinf(t * 5.7f); break;
      case FACE_ANGRY:    // 生氣：發抖
        g.yaw += 2.2f * sinf(t * 52); g.roll += 1.5f * sinf(t * 47); g.dx += 1.5f * sinf(t * 61); break;
      case FACE_SURPRISE: // 驚訝：向上彈一下，然後微微顫抖
        if (ts < 0.5f) g.dy -= 16 * sinf(PI_ * ts / 0.5f);
        g.yaw += 1.2f * sinf(t * 45); break;
      case FACE_EXCITED:  // 興奮：快速彈跳 + 左右搖晃
        g.dy -= 8 * fabsf(sinf(t * 7.5f)); g.yaw += 10 * sinf(t * 3.5f); g.roll += 8 * sinf(t * 3.5f + 1); break;
      case FACE_CONFUSED: // 困惑：歪頭來回晃
        g.roll += 12 * sinf(t * 1.3f); g.yaw += 10 * sinf(t * 0.65f); g.pitch += 3 * sinf(t * 1.3f + 1); break;
      case FACE_CARING:   // 溫柔：慢慢左右輕晃、輕輕點頭（像在說「我在這裡」）
        g.roll += 5 * sinf(t * 1.0f); g.dy += 2 * sinf(t * 1.0f); g.pitch -= 4 * pulse(t * 0.9f, 6); break;
      case FACE_SHY:      // 害羞：扭來扭去，偶爾偷看一眼
        g.dx += 5 * sinf(t * 1.1f); g.roll += 4 * sinf(t * 0.9f); g.yaw += 18 * pulse(t * 1.2f, 4); break;
      case FACE_SLEEP:    // 睡覺：慢慢搖、偶爾點頭打盹
        g.dy += 2 * sinf(t * 1.3f); g.roll += 3 * sinf(t * 0.45f); g.pitch -= 6 * pulse(t * 0.5f, 10); break;
      case FACE_OFFLINE:  // 離線：無精打采地左右張望找訊號
        g.yaw += 14 * sinf(t * 0.8f); g.dy += 1.5f * sinf(t * 1.6f); break;
      default: break;
    }
    if (kickT_ >= 0) g.dy -= 11 * sinf(PI_ * kickT_ / 0.35f);   // 切換表情時小跳一下
  }
  float tSet_ = 0, kickT_ = -1;

  float yawnAmt() const {                          // 打哈欠的張嘴程度 0..1（慢慢張開、停一下、閉上）
    if (face_ != FACE_IDLE || gestT_ < 0 || gestType_ != G_YAWN) return 0;
    float u = gestT_ / gestDur_;
    float a = u < 0.35f ? u / 0.35f : (u < 0.7f ? 1.0f : (1 - u) / 0.3f);
    return a * a * (3 - 2 * a);
  }

  // ---- 腮紅（害羞、溫柔）----
  static constexpr float kBlushR = 11.0f;
  float blush_ = 0, blushX_[2] = {}, blushY_[2] = {};
  int blushN_ = 0;
  void drawBlush(float cx, float cy) {             // 橫向橢圓、邊緣柔和的粉紅色
    for (int sy = (int)(cy - kBlushR * 0.6f - 2); sy <= (int)(cy + kBlushR * 0.6f + 2); sy++)
      for (int sx = (int)(cx - kBlushR - 2); sx <= (int)(cx + kBlushR + 2); sx++) {
        float dx = (sx + 0.5f - cx) / kBlushR, dy = (sy + 0.5f - cy) / (kBlushR * 0.6f);
        float a = (1 - sqrtf(dx * dx + dy * dy)) * 2.5f;
        if (a <= 0) continue;
        a = (a > 1 ? 1 : a) * blush_ * 0.75f;
        int ix = sx - FACE_RX0, iy = sy - FACE_RY0 - bandY0_;
        if ((unsigned)ix >= (unsigned)FACE_RW || (unsigned)iy >= (unsigned)bandRows_) continue;
        uint16_t v = rgb565((uint8_t)(255 * a), (uint8_t)(110 * a), (uint8_t)(150 * a));
        fb_[iy * FACE_RW + ix] = (v >> 8) | (v << 8);
      }
  }

  // (t,e) 繞著它們張成的平面轉 a：t' = t cos + e sin, e' = e cos - t sin
  static void rot3(float *t, float *e, float a) {
    float c = cosf(a), s = sinf(a);
    for (int i = 0; i < 3; i++) { float ti = t[i], ei = e[i]; t[i] = ti * c + ei * s; e[i] = ei * c - ti * s; }
  }

  static float sdBox(float qx, float qy, float hw, float hh, float r) {
    float dx = fabsf(qx) - (hw - r), dy = fabsf(qy) - (hh - r);
    float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0;
    float m = dx > dy ? dx : dy; if (m > 0) m = 0;
    return sqrtf(ox * ox + oy * oy) + m - r;
  }

  static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

  // 帶狀緩衝（目前正在畫的那一條）
  int bandY0_ = 0, bandRows_ = 0;
  uint16_t full_ = 0xFFFF;                         // 目前眼睛顏色（不透明，已 byte-swap）

  void markRows(int lo, int hi) {
    if (lo < 0) lo = 0;
    if (hi > FACE_RH - 1) hi = FACE_RH - 1;
    if (lo > hi) return;
    if (lo < rowLo_) rowLo_ = lo;
    if (hi > rowHi_) rowHi_ = hi;
  }

  inline void put(int sx, int sy, float a) {      // 以目前眼睛顏色 * 透明度 寫入像素（已 byte-swap 給 SPI）
    int ix = sx - FACE_RX0, iy = sy - FACE_RY0 - bandY0_;
    if ((unsigned)ix >= (unsigned)FACE_RW || (unsigned)iy >= (unsigned)bandRows_) return;
    uint16_t v = rgb565((uint8_t)(col_[0] * a), (uint8_t)(col_[1] * a), (uint8_t)(col_[2] * a));
    fb_[iy * FACE_RW + ix] = (v >> 8) | (v << 8);
  }

  // 一隻眼睛這幀的幾何（prepare 算好，raster 每條帶狀緩衝重複使用）
  struct EyeGeo { float cx, cy, Xx, Xy, Yx, Yy, inv, sdet, hw, hh, r; int x0, x1, y0, y1; };
  EyeGeo eyes_[3];                                 // 兩隻眼睛 + 嘴巴
  int eyeN_ = 0;
  int rowLo_ = FACE_RH, rowHi_ = -1;
  bool dotsOn_ = false;
  float dotAmt_[3] = {}, dotR_[3] = {};
  static constexpr float kDotX[3] = {140, 162, 184}, kDotY[3] = {74, 64, 60}, kDotR[3] = {4.0f, 5.0f, 6.0f};

  // 球面上的一隻眼睛：膠囊先傾斜，再被球面切線座標 (ax,ay)=水平軸、(nx,ny)=垂直軸 變形（擠扁）
  void prepEye(float cx, float cy, float w, float h, float tilt, float ax, float ay, float nx, float ny) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    float ct = cosf(tilt), st = sinf(tilt);
    EyeGeo e;
    e.cx = cx; e.cy = cy;
    e.Xx = ax * ct + nx * st; e.Xy = ay * ct + ny * st;        // 膠囊局部 x 軸在螢幕上的方向
    e.Yx = -ax * st + nx * ct; e.Yy = -ay * st + ny * ct;      // 局部 y 軸
    float det = e.Xx * e.Yy - e.Xy * e.Yx;
    if (fabsf(det) < 0.02f) return;
    e.inv = 1.0f / det; e.sdet = sqrtf(fabsf(det));
    e.hw = w * 0.5f; e.hh = h * 0.5f; e.r = e.hw < e.hh ? e.hw : e.hh;
    // 精確外框：局部 (±hw, ±hh)（加上反鋸齒邊）映到螢幕 = u*X + v*Y
    float m = 0.5f / e.sdet, ew = e.hw + m, eh = e.hh + m;
    float Rx = fabsf(e.Xx) * ew + fabsf(e.Yx) * eh + 1, Ry = fabsf(e.Xy) * ew + fabsf(e.Yy) * eh + 1;
    e.y0 = (int)floorf(cy - Ry); e.y1 = (int)ceilf(cy + Ry);
    e.x0 = (int)floorf(cx - Rx); e.x1 = (int)ceilf(cx + Rx);
    if (e.y0 < FACE_RY0) e.y0 = FACE_RY0;
    if (e.y1 > FACE_RY0 + FACE_RH - 1) e.y1 = FACE_RY0 + FACE_RH - 1;
    if (e.x0 < FACE_RX0) e.x0 = FACE_RX0;
    if (e.x1 > FACE_RX0 + FACE_RW - 1) e.x1 = FACE_RX0 + FACE_RW - 1;
    if (e.y0 > e.y1 || e.x0 > e.x1) return;
    eyes_[eyeN_++] = e;
    markRows(e.y0 - FACE_RY0, e.y1 - FACE_RY0);
  }

  void drawEye(const EyeGeo &e) {
    int y0 = e.y0, y1 = e.y1;
    int by0 = FACE_RY0 + bandY0_, by1 = by0 + bandRows_ - 1;   // 只畫落在這條帶狀緩衝的列
    if (y0 < by0) y0 = by0;
    if (y1 > by1) y1 = by1;
    const float du = e.Yy * e.inv, dv = -e.Xy * e.inv;          // 往右一格，局部座標的增量
    for (int sy = y0; sy <= y1; sy++) {
      float py = sy + 0.5f - e.cy, px = e.x0 + 0.5f - e.cx;
      float u = (e.Yy * px - e.Yx * py) * e.inv;                 // 反矩陣：螢幕 → 膠囊局部座標
      float v = (-e.Xy * px + e.Xx * py) * e.inv;
      uint16_t *row = fb_ + (sy - by0) * FACE_RW;
      for (int sx = e.x0; sx <= e.x1; sx++, u += du, v += dv) {
        float d = sdBox(u, v, e.hw, e.hh, e.r) * e.sdet;
        if (d < -0.5f) row[sx - FACE_RX0] = full_;                         // 完全在裡面：不用算透明度
        else if (d < 0.5f) put(sx, sy, 0.5f - d);
      }
    }
  }

  void drawDot(float cx, float cy, float r, float amt) {
    for (int sy = (int)(cy - r - 2); sy <= (int)(cy + r + 2); sy++)
      for (int sx = (int)(cx - r - 2); sx <= (int)(cx + r + 2); sx++) {
        float dx = sx + 0.5f - cx, dy = sy + 0.5f - cy;
        float al = (0.5f - (sqrtf(dx * dx + dy * dy) - r)) * amt;
        if (al > 0) put(sx, sy, al > 1 ? 1 : al);
      }
  }
};
