// ============================================================================
// 03_Animations.ino - 燈光狀態機、常態多流星燈流、30-CH 光訊特效、磁簧效果一 & 二
//
// 狀態總覽：
//   1. STATE_BOOT_TEST_9S  : (可選) 開機 9 秒逐一點亮再熄滅自檢（ENABLE_BOOT_TEST_9S）
//   2. STATE_AMBIENT_FLOW  : 裝置常態流星帶尾翼燈流：
//                            - 平常全體維持底亮 30 PWM
//                            - 每隨機 5~15 秒自動滑過一顆流星（峰值 210，尾翼漸減）
//                            - 按壓 Pin 14 磁簧（次數 1~10）可立即疊加發射新流星（最多 6 道同時滑行）
//   3. STATE_MESSAGE_FLOW  : 收到 Socket.IO 'esp-msg' 完整演出：
//                            3 趟重疊 30-CH 光流 -> 目標郵筒呼吸 -> 全體快亮 210 ->
//                            正常速度淡出至 30 -> 回到常態流星燈流
//   4. STATE_REED_EFFECT1  : 磁簧連按 > 10 次（11~20）：奇數 / 偶數組交錯快亮慢暗
//   5. STATE_REED_EFFECT2  : 磁簧連按 > 20 次：30 燈每 0.2s 隨機 0~50 / 15~230 快速淡入淡出
// ============================================================================

static uint8_t  sysState       = STATE_AMBIENT_FLOW;
static uint32_t lastAnimTickMs = 0;

// 追蹤當前 30 通道最後輸出的亮度，讓各狀態間切換平滑零跳動
static float    lastRenderedPwm[NUM_LEDS] = {0};

// 開機 9 秒測試狀態
static uint32_t bootStartMs    = 0;

// 常態多流星池（常態自動流星 50~250 PWM；磁簧按壓流星 0~250 PWM，最多 6 道疊加）
static const uint8_t MAX_ACTIVE_METEORS = 6;
static bool     meteorSlotActive[MAX_ACTIVE_METEORS]  = {false};
static bool     meteorSlotIsReed[MAX_ACTIVE_METEORS]  = {false};
static uint32_t meteorSlotStartMs[MAX_ACTIVE_METEORS] = {0};
static uint32_t nextAutoMeteorAtMs                    = 0;
static bool     wasInReedMeteorMode                   = false;

// 磁簧效果結束後平滑歸回常態底亮 30 之過渡狀態
static bool     ambientBlendActive           = false;
static uint32_t ambientBlendStartMs          = 0;
static float    ambientBlendFromPwm[NUM_LEDS] = {0};

// 外部 esp-msg 光訊特效緩衝區（無動態記憶體配置）
static uint8_t  msgSamples[NUM_LEDS]       = {0};
static uint8_t  msgTargetMailbox           = 1;            // 1..5
static uint8_t  msgTargetChannelIdx        = MAILBOX_CH[0]; // 5, 8, 16, 22, 26 (CH.06, 09, 17, 23, 27)
static uint32_t msgTriggerMs               = 0;
static bool     msgOutroCaptured           = false;
static float    msgOutroStartPwm[NUM_LEDS] = {0};

// 磁簧效果一（奇數 / 偶數兩組獨立包絡線，按一下奇數亮、再按一下偶數亮）
static bool     fx1NextIsOdd      = true;
static bool     fx1OddActive      = false;
static uint32_t fx1OddStartMs     = 0;
static float    fx1OddStartPwm    = 0.0f;
static bool     fx1EvenActive     = false;
static uint32_t fx1EvenStartMs    = 0;
static float    fx1EvenStartPwm   = 0.0f;

// 磁簧效果二（30 通道各自獨立高頻快速亮起 -> fade out，隨機分配 0~50 或 15~230）
static uint32_t fx2CycleStartMs[NUM_LEDS] = {0};
static uint32_t fx2CycleLenMs[NUM_LEDS]   = {0};
static float    fx2StartPwm[NUM_LEDS]     = {0};
static float    fx2PeakPwm[NUM_LEDS]      = {0};
static float    fx2FloorPwm[NUM_LEDS]     = {0};

// 統一輸出介面：同步紀錄 lastRenderedPwm 並寫入 Core 0 高解析 PWM
static inline void writeAnimChannelPwm(uint8_t ch, float pwm) {
  float clamped = constrain(pwm, 0.0f, 255.0f);
  lastRenderedPwm[ch] = clamped;
  setLedPwmFloat(ch, clamped);
}

// ----------------------------------------------------------------------------
// 常態流星池輔助函式
// ----------------------------------------------------------------------------
static void clearAllMeteors() {
  for (uint8_t s = 0; s < MAX_ACTIVE_METEORS; s++) {
    meteorSlotActive[s] = false;
    meteorSlotIsReed[s] = false;
  }
  wasInReedMeteorMode = false;
}

static void scheduleNextAutoMeteor(uint32_t nowMs, bool useFirstShortDelay) {
  uint32_t waitMs = useFirstShortDelay
                      ? METEOR_FIRST_DELAY_MS
                      : (uint32_t)random((long)METEOR_INTERVAL_MIN_MS,
                                         (long)METEOR_INTERVAL_MAX_MS + 1L);
  nextAutoMeteorAtMs = nowMs + waitMs;
}

static void spawnAmbientMeteor(uint32_t nowMs, bool isReedTriggered) {
  // 優先尋找空槽；若 6 道全滿則覆寫最早發射的那一道
  uint8_t chosen = 0;
  uint32_t oldestAge = 0;

  for (uint8_t s = 0; s < MAX_ACTIVE_METEORS; s++) {
    if (!meteorSlotActive[s]) {
      chosen = s;
      break;
    }
    uint32_t age = nowMs - meteorSlotStartMs[s];
    if (age >= oldestAge) {
      oldestAge = age;
      chosen = s;
    }
  }

  meteorSlotActive[chosen]  = true;
  meteorSlotIsReed[chosen]  = isReedTriggered;
  meteorSlotStartMs[chosen] = nowMs;
}

// ============================================================================
// Function 1：裝置常態流星帶尾翼燈流特效
//   - 常態自動流星：底亮 50 -> 峰值 250 PWM
//   - 磁簧按壓流星（次數 1~10）：底亮 0 -> 峰值 250 PWM，結束後平滑回升至底亮 50
// ============================================================================
void updateAmbientLightFlow(uint32_t nowMs) {
  // 檢查是否到達自動流星時間
  if ((int32_t)(nowMs - nextAutoMeteorAtMs) >= 0) {
    spawnAmbientMeteor(nowMs, false);
    scheduleNextAutoMeteor(nowMs, false);
  }

  // 清除已跑完的流星槽位，並計算每個通道由所有流星疊加出的最大強度
  float maxIntensity[NUM_LEDS] = {0};
  bool hasActiveReedMeteor = false;
  const float startPos = -METEOR_HEAD_LEAD_FEATHER;
  const float endPos   = (float)(NUM_LEDS - 1) + METEOR_TAIL_LEN + 0.5f;

  for (uint8_t s = 0; s < MAX_ACTIVE_METEORS; s++) {
    if (!meteorSlotActive[s]) continue;

    const uint32_t elapsedMs = nowMs - meteorSlotStartMs[s];
    if (elapsedMs >= METEOR_DURATION_MS) {
      meteorSlotActive[s] = false;
      meteorSlotIsReed[s] = false;
      continue;
    }

    if (meteorSlotIsReed[s]) {
      hasActiveReedMeteor = true;
    }

    const float progress = (float)elapsedMs / (float)METEOR_DURATION_MS;
    const float headPos  = startPos + progress * (endPos - startPos);

    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      const float distBehindHead = headPos - (float)ch;
      float intensity = 0.0f;

      if (distBehindHead >= -METEOR_HEAD_LEAD_FEATHER && distBehindHead < 0.0f) {
        float lead = 1.0f + (distBehindHead / METEOR_HEAD_LEAD_FEATHER);
        intensity  = lead * lead * (3.0f - 2.0f * lead);
      } else if (distBehindHead >= 0.0f && distBehindHead <= METEOR_TAIL_LEN) {
        float norm = 1.0f - (distBehindHead / METEOR_TAIL_LEN);
        intensity  = powf(constrain(norm, 0.0f, 1.0f), METEOR_TAIL_DECAY_GAMMA);
      }

      if (intensity > maxIntensity[ch]) {
        maxIntensity[ch] = intensity;
      }
    }
  }

  // 當最後一道「0~250 磁簧流星」結束時，平滑過渡回常態底亮 50 PWM
  if (wasInReedMeteorMode && !hasActiveReedMeteor) {
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      ambientBlendFromPwm[ch] = lastRenderedPwm[ch];
    }
    ambientBlendStartMs = nowMs;
    ambientBlendActive  = true;
  }
  wasInReedMeteorMode = hasActiveReedMeteor;

  float blendT = 1.0f;
  if (ambientBlendActive) {
    uint32_t bElapsed = nowMs - ambientBlendStartMs;
    if (bElapsed >= REED_EXIT_BLEND_MS) {
      ambientBlendActive = false;
      blendT = 1.0f;
    } else {
      float u = (float)bElapsed / (float)REED_EXIT_BLEND_MS;
      blendT = u * u * (3.0f - 2.0f * u);
    }
  }

  const float basePwm = hasActiveReedMeteor
                          ? (float)REED_METEOR_BASE_PWM
                          : (float)AMBIENT_BASE_PWM;
  const float peakPwm = hasActiveReedMeteor
                          ? (float)REED_METEOR_PEAK_PWM
                          : (float)AMBIENT_PEAK_PWM;
  const float spanPwm = peakPwm - basePwm;

  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    float targetPwm = basePwm + maxIntensity[ch] * spanPwm;
    if (ambientBlendActive && !hasActiveReedMeteor) {
      targetPwm = ambientBlendFromPwm[ch] * (1.0f - blendT) + targetPwm * blendT;
    }
    writeAnimChannelPwm(ch, targetPwm);
  }
}

// ============================================================================
// Function 2：9 秒逐一點亮再熄滅自檢（0~4.5s 逐一亮，4.5~9.0s 逐一滅）
// ============================================================================
static bool updateBootSequential9s(uint32_t nowMs) {
  const uint32_t elapsedMs = nowMs - bootStartMs;
  if (elapsedMs >= BOOT_CYCLE_DURATION_MS) {
    return false;
  }

  const uint8_t step = (uint8_t)(elapsedMs / BOOT_STEP_DURATION_MS);
  if (step < NUM_LEDS) {
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
      writeAnimChannelPwm(i, (i <= step) ? (float)BOOT_TEST_ON_PWM : 0.0f);
    }
  } else {
    const uint8_t offCount = (uint8_t)(step - NUM_LEDS + 1);
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
      writeAnimChannelPwm(i, (i >= offCount) ? (float)BOOT_TEST_ON_PWM : 0.0f);
    }
  }
  return true;
}

// ============================================================================
// Function 3：收到 esp-msg 之 30 道取樣光訊燈流 + 結尾全體 210 -> 30 轉場
// ============================================================================
static float sampleStreamBrightness(const uint8_t *samples, float samplePos) {
  if (samplePos <= -1.0f || samplePos >= (float)NUM_LEDS) {
    return 0.0f;
  }

  float edgeEnv = 1.0f;
  if (samplePos < 0.0f) {
    edgeEnv = samplePos + 1.0f;
  } else if (samplePos > (float)(NUM_LEDS - 1)) {
    edgeEnv = (float)NUM_LEDS - samplePos;
  }

  float clamped = constrain(samplePos, 0.0f, (float)(NUM_LEDS - 1));
  int i0        = (int)floorf(clamped);
  int i1        = (i0 + 1 < NUM_LEDS) ? (i0 + 1) : i0;
  float frac    = clamped - (float)i0;

  float rawNorm = ((float)samples[i0] * (1.0f - frac) + (float)samples[i1] * frac) / 255.0f;
  float shaped  = (rawNorm <= 0.04f) ? 0.0f : powf(rawNorm, 1.32f);
  return shaped * edgeEnv;
}

static void evalStreamAndBreathAt(uint32_t elapsedMs, float *outPwm) {
  const float totalTravel = (float)(NUM_LEDS * 2);

  const uint32_t pass3StartMs      = (STREAM_PASS_COUNT - 1) * PASS_STRIDE_MS;
  const float    targetArrivalFrac = (float)msgTargetChannelIdx / totalTravel;
  const uint32_t breathStartMs     = pass3StartMs + (uint32_t)(PASS_DURATION_MS * (targetArrivalFrac + 0.16f));

  float breathLevel = 0.0f;
  if (elapsedMs >= breathStartMs) {
    const uint32_t breathElapsed = elapsedMs - breathStartMs;
    float fade       = min(1.0f, (float)breathElapsed / (float)BREATH_FADE_IN_MS);
    float smoothFade = fade * fade * (3.0f - 2.0f * fade);
    float wave       = 0.5f - 0.5f * cosf(((float)breathElapsed / (float)BREATH_PERIOD_MS) * TWO_PI);
    breathLevel      = smoothFade * (0.14f + 0.86f * wave);
  }

  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    float streamVal = 0.0f;

    for (uint8_t pass = 0; pass < STREAM_PASS_COUNT; pass++) {
      int32_t passElapsed = (int32_t)elapsedMs - (int32_t)(pass * PASS_STRIDE_MS);
      if (passElapsed < 0 || passElapsed > (int32_t)PASS_DURATION_MS) continue;

      float u         = (float)passElapsed / (float)PASS_DURATION_MS;
      float headPos   = u * totalTravel;
      float samplePos = headPos - (float)ch;
      float v         = sampleStreamBrightness(msgSamples, samplePos);
      if (v > streamVal) {
        streamVal = v;
      }
    }

    float outNorm = streamVal;
    if (ch == msgTargetChannelIdx && breathLevel > outNorm) {
      outNorm = breathLevel;
    }

    outPwm[ch] = constrain(outNorm, 0.0f, 1.0f) * 255.0f;
  }
}

static bool updateMessageLightFlow(uint32_t nowMs) {
  const uint32_t elapsedMs = nowMs - msgTriggerMs;
  if (elapsedMs >= MSG_TOTAL_DURATION_MS) {
    return false;
  }

  // 階段 1 & 2：3 趟 30-CH 重疊光流 + 目標橘色郵筒呼吸燈
  if (elapsedMs < MSG_BREATH_END_MS) {
    float framePwm[NUM_LEDS];
    evalStreamAndBreathAt(elapsedMs, framePwm);
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      writeAnimChannelPwm(ch, framePwm[ch]);
    }
    return true;
  }

  if (!msgOutroCaptured) {
    evalStreamAndBreathAt(MSG_BREATH_END_MS, msgOutroStartPwm);
    msgOutroCaptured = true;
  }

  // 階段 3：所有 30 顆燈筒 fade in 亮起至 255 PWM
  if (elapsedMs < MSG_OUTRO_PEAK_START_MS) {
    float t = (float)(elapsedMs - MSG_BREATH_END_MS) / (float)MSG_OUTRO_FADE_IN_MS;
    t = constrain(t, 0.0f, 1.0f);
    float eased = 1.0f - (1.0f - t) * (1.0f - t);
    const float peak = (float)MSG_OUTRO_PEAK_PWM;
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      float pwmF = msgOutroStartPwm[ch] + (peak - msgOutroStartPwm[ch]) * eased;
      writeAnimChannelPwm(ch, pwmF);
    }
    return true;
  }

  // 階段 3.5：255 PWM 短暫峰值停頓
  if (elapsedMs < MSG_OUTRO_FADEOUT_MS) {
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      writeAnimChannelPwm(ch, (float)MSG_OUTRO_PEAK_PWM);
    }
    return true;
  }

  // 階段 4：所有 30 顆燈筒平滑 fade out 至常態底亮 50 PWM
  {
    float t = (float)(elapsedMs - MSG_OUTRO_FADEOUT_MS) / (float)MSG_OUTRO_FADE_OUT_MS;
    t = constrain(t, 0.0f, 1.0f);
    float smoothT = t * t * (3.0f - 2.0f * t);
    const float pwmF = (float)MSG_OUTRO_PEAK_PWM
                       - smoothT * (float)(MSG_OUTRO_PEAK_PWM - AMBIENT_BASE_PWM);
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      writeAnimChannelPwm(ch, pwmF);
    }
  }

  return true;
}

// ============================================================================
// Function 4：磁簧效果一（奇數／偶數兩組交錯閃亮：快速亮起、流暢緩慢漸暗）
//   - LED 1,3,5,...,29 (0-based 偶數 index) 為奇數組
//   - LED 2,4,6,...,30 (0-based 奇數 index) 為偶數組
//   - 每次按壓交替觸發：第 1 下奇數組亮、第 2 下偶數組亮，兩組各自獨立漸暗互不打斷
// ============================================================================
static float evalEffect1GroupPwm(bool &active, uint32_t startMs, float startPwm, uint32_t nowMs) {
  if (!active) return (float)EFFECT1_FLOOR_PWM;

  const uint32_t elapsedMs = nowMs - startMs;
  const float peak  = (float)EFFECT1_PEAK_PWM;
  const float floor = (float)EFFECT1_FLOOR_PWM;

  if (elapsedMs < EFFECT1_FADE_IN_MS) {
    float t = (float)elapsedMs / (float)EFFECT1_FADE_IN_MS;
    float eased = 1.0f - (1.0f - t) * (1.0f - t);
    return startPwm + (peak - startPwm) * eased;
  }

  const uint32_t decayMs = elapsedMs - EFFECT1_FADE_IN_MS;
  if (decayMs < EFFECT1_FADE_OUT_MS) {
    float t = (float)decayMs / (float)EFFECT1_FADE_OUT_MS;
    // 流暢漸暗曲線（速度適中、125 FPS 下無階梯卡頓）
    float remain = powf(constrain(1.0f - t, 0.0f, 1.0f), 1.75f);
    return floor + (peak - floor) * remain;
  }

  active = false;
  return floor;
}

static void updateReedEffect1(uint32_t nowMs) {
  const float oddPwm  = evalEffect1GroupPwm(fx1OddActive,  fx1OddStartMs,  fx1OddStartPwm,  nowMs);
  const float evenPwm = evalEffect1GroupPwm(fx1EvenActive, fx1EvenStartMs, fx1EvenStartPwm, nowMs);

  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    // 1-based 奇數 LED (1,3,...,29) 對應 ch = 0,2,...,28
    const bool isOddLed = ((ch & 1U) == 0);
    writeAnimChannelPwm(ch, isOddLed ? oddPwm : evenPwm);
  }
}

// ============================================================================
// Function 5：磁簧效果二（30 通道獨立高頻「快速亮起 -> 平滑 fade out」）
//   - 每顆 LED 各自以 110~160ms 高頻率獨立重抽亮度區間：0~50 或 15~230
//   - 前 22ms 快速亮起至峰值，隨後平順 fade out 至該區間底亮（0 或 15）
//   - 無視後續按壓節奏持續閃爍，直到超過 1 秒未按壓才停止歸零
// ============================================================================
static void rollEffect2ChannelPulse(uint8_t ch, uint32_t startMs) {
  fx2CycleStartMs[ch] = startMs;
  fx2CycleLenMs[ch]   = (uint32_t)random((long)EFFECT2_PERIOD_MIN_MS,
                                         (long)EFFECT2_PERIOD_MAX_MS + 1L);
  fx2StartPwm[ch]     = lastRenderedPwm[ch];

  // 隨機分配兩種亮度區間：0~50 或 15~230
  const bool useHighRange = (random(2) == 1);
  if (useHighRange) {
    fx2FloorPwm[ch] = (float)EFFECT2_HIGH_MIN_PWM; // 15
    fx2PeakPwm[ch]  = (float)random(130, (long)EFFECT2_HIGH_MAX_PWM + 1L); // 130~230
  } else {
    fx2FloorPwm[ch] = (float)EFFECT2_LOW_MIN_PWM;  // 0
    fx2PeakPwm[ch]  = (float)random(26, (long)EFFECT2_LOW_MAX_PWM + 1L);   // 26~50
  }
}

static void updateReedEffect2(uint32_t nowMs) {
  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    uint32_t elapsed = nowMs - fx2CycleStartMs[ch];
    if (elapsed >= fx2CycleLenMs[ch]) {
      rollEffect2ChannelPulse(ch, nowMs);
      elapsed = 0;
    }

    float pwmF = fx2FloorPwm[ch];
    if (elapsed < EFFECT2_ATTACK_MS) {
      // 快速亮起（22ms ease-out 瞬升至隨機峰值）
      float t = (float)elapsed / (float)EFFECT2_ATTACK_MS;
      float eased = 1.0f - (1.0f - t) * (1.0f - t);
      pwmF = fx2StartPwm[ch] + (fx2PeakPwm[ch] - fx2StartPwm[ch]) * eased;
    } else {
      // 平滑 fade out 回落至該區間底亮（0 或 15）
      uint32_t decayLen = (fx2CycleLenMs[ch] > EFFECT2_ATTACK_MS)
                            ? (fx2CycleLenMs[ch] - EFFECT2_ATTACK_MS)
                            : 1UL;
      float t = constrain((float)(elapsed - EFFECT2_ATTACK_MS) / (float)decayLen, 0.0f, 1.0f);
      float remain = powf(1.0f - t, 1.8f);
      pwmF = fx2FloorPwm[ch] + (fx2PeakPwm[ch] - fx2FloorPwm[ch]) * remain;
    }

    writeAnimChannelPwm(ch, pwmF);
  }
}

// ============================================================================
// 公開狀態機控制函式（供 Socket.IO 與 06_ReedSwitch 呼叫）
// ============================================================================

void triggerMessageLightFlow(const uint8_t *samples, uint8_t mailbox1to5) {
  for (uint8_t i = 0; i < NUM_LEDS; i++) {
    msgSamples[i] = samples[i];
  }
  uint8_t mb = constrain(mailbox1to5, (uint8_t)1, MAILBOX_COUNT);
  msgTargetMailbox    = mb;
  msgTargetChannelIdx = MAILBOX_CH[mb - 1];
  msgTriggerMs        = millis();
  msgOutroCaptured    = false;
  ambientBlendActive  = false;
  clearAllMeteors();
  reedSwitchResetCombo();
  sysState = STATE_MESSAGE_FLOW;

  Serial.printf("[Anim] 啟動 30-CH 光訊燈流 -> 郵筒 #%u (CH.%02u)，結束後全體 210->30 淡出回常態\n",
                msgTargetMailbox,
                (unsigned)(msgTargetChannelIdx + 1));
}

// 磁簧按壓（次數 1..10）：立即送出一道 0~250 PWM 高對比流星
void onReedTriggerMeteor() {
  if (sysState == STATE_MESSAGE_FLOW || sysState == STATE_BOOT_TEST_9S) {
    return;
  }
  uint32_t nowMs = millis();
  sysState = STATE_AMBIENT_FLOW;
  ambientBlendActive = false;
  spawnAmbientMeteor(nowMs, true);
  scheduleNextAutoMeteor(nowMs, false);
}

// 磁簧連按（次數 11..20）：進入／觸發效果一（奇數、偶數組交錯快亮慢暗）
void onReedTriggerEffect1(uint16_t pressCount) {
  if (sysState == STATE_MESSAGE_FLOW || sysState == STATE_BOOT_TEST_9S) {
    return;
  }
  uint32_t nowMs = millis();

  if (sysState != STATE_REED_EFFECT1) {
    sysState        = STATE_REED_EFFECT1;
    fx1NextIsOdd    = true;
    fx1OddActive    = false;
    fx1EvenActive   = false;
    ambientBlendActive = false;
    clearAllMeteors();
    Serial.printf("[Reed] 連按第 %u 次 -> 進入效果一（奇偶交錯快亮漸暗）\n", (unsigned)pressCount);
  }

  if (fx1NextIsOdd) {
    fx1OddStartPwm = lastRenderedPwm[0];
    fx1OddStartMs  = nowMs;
    fx1OddActive   = true;
  } else {
    fx1EvenStartPwm = lastRenderedPwm[1];
    fx1EvenStartMs  = nowMs;
    fx1EvenActive   = true;
  }
  fx1NextIsOdd = !fx1NextIsOdd;
}

// 磁簧連按（次數 > 20）：進入效果二（每 0.2s 亂數快速 fade in/out，無視後續按壓時機）
void onReedTriggerEffect2(uint16_t pressCount) {
  if (sysState == STATE_MESSAGE_FLOW || sysState == STATE_BOOT_TEST_9S) {
    return;
  }
  if (sysState == STATE_REED_EFFECT2) {
    // 已在效果二中：亂數變化固定依 0.2s 獨立節奏進行，不因按壓重置時機
    return;
  }

  uint32_t nowMs = millis();
  sysState           = STATE_REED_EFFECT2;
  ambientBlendActive = false;
  clearAllMeteors();

  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    // 隨機微錯開各通道初始相位（0~90ms），讓 30 顆燈一進入就有自然的星火閃動感
    uint32_t phaseOffset = (uint32_t)random(0, 91);
    rollEffect2ChannelPulse(ch, nowMs - phaseOffset);
  }

  Serial.printf("[Reed] 連按第 %u 次 -> 進入效果二（高頻快速亮起再 fade out，0~50 / 15~230）\n",
                (unsigned)pressCount);
}

// 磁簧按壓間隔超過 1 秒：停止效果一／二，平滑退回常態流星燈流
void onReedComboTimeout() {
  if (sysState != STATE_REED_EFFECT1 && sysState != STATE_REED_EFFECT2) {
    return;
  }

  uint32_t nowMs = millis();
  for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
    ambientBlendFromPwm[ch] = lastRenderedPwm[ch];
  }
  ambientBlendStartMs = nowMs;
  ambientBlendActive  = true;
  clearAllMeteors();
  scheduleNextAutoMeteor(nowMs, false);
  sysState = STATE_AMBIENT_FLOW;

  Serial.println("[Reed] 超過 1 秒未按壓 -> 停止特效、計數歸零並平滑回到常態流星燈流");
}

void animationsInit() {
  uint32_t nowMs = millis();
  lastAnimTickMs     = nowMs;
  bootStartMs        = nowMs;
  ambientBlendActive = false;
  clearAllMeteors();
  scheduleNextAutoMeteor(nowMs, true);

  if (ENABLE_BOOT_TEST_9S) {
    sysState = STATE_BOOT_TEST_9S;
    Serial.println("[Anim] 啟動開機 9 秒逐一點亮再熄滅測試...");
  } else {
    sysState = STATE_AMBIENT_FLOW;
    for (uint8_t ch = 0; ch < NUM_LEDS; ch++) {
      writeAnimChannelPwm(ch, (float)AMBIENT_BASE_PWM);
    }
    Serial.printf("[Anim] 進入常態流星燈流模式 (底亮 %u，流星峰值 %u)\n",
                  AMBIENT_BASE_PWM, AMBIENT_PEAK_PWM);
  }
}

void animationsTick() {
  uint32_t nowMs = millis();
  if (nowMs - lastAnimTickMs < ANIM_UPDATE_INTERVAL_MS) {
    return;
  }
  lastAnimTickMs = nowMs;

  switch (sysState) {
    case STATE_BOOT_TEST_9S:
      if (!updateBootSequential9s(nowMs)) {
        scheduleNextAutoMeteor(nowMs, true);
        sysState = STATE_AMBIENT_FLOW;
        Serial.println("[Anim] 9 秒開機測試完成 -> 進入常態流星燈流模式");
      }
      break;

    case STATE_MESSAGE_FLOW:
      if (!updateMessageLightFlow(nowMs)) {
        ambientBlendActive = false;
        clearAllMeteors();
        scheduleNextAutoMeteor(nowMs, false);
        sysState = STATE_AMBIENT_FLOW;
        Serial.println("[Anim] 光訊與 210->30 淡出完成 -> 回到常態流星燈流模式");
      }
      break;

    case STATE_REED_EFFECT1:
      updateReedEffect1(nowMs);
      break;

    case STATE_REED_EFFECT2:
      updateReedEffect2(nowMs);
      break;

    case STATE_AMBIENT_FLOW:
    default:
      updateAmbientLightFlow(nowMs);
      break;
  }
}
