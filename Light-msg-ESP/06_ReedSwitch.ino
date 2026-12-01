// ============================================================================
// 06_ReedSwitch.ino - Pin 14 磁簧開關防彈跳、連按累積計數與 1 秒超時歸零
//
// 接線與電氣邏輯：
//   - 磁簧開關兩端接在 GPIO 14 與 GND，啟用 ESP32 內部上拉電阻 (INPUT_PULLUP)
//   - 常態（未按壓）：開關短路接 GND -> 讀值為 LOW
//   - 按壓（觸發）  ：開關斷路打開   -> 讀值為 HIGH
//   - 偵測到穩定 LOW -> HIGH 上升沿視為「按壓一次」
//
// 連按累積規則（兩次按壓間隔 <= 1000 ms 持續累加，超過 1000 ms 歸零）：
//   - 第  1 ~ 10 次 : 於常態燈流立即送出一道流星
//   - 第 11 ~ 20 次 : 觸發效果一（奇數／偶數交錯快速亮起、緩慢漸暗）
//   - 第 21 次以上  : 觸發效果二（30 通道每 0.2s 亂數 0~50 / 15~230 快速淡入淡出）
//   - 間隔超過 1 秒 : 停止效果一／二、計數歸零，平滑回到常態流星燈流
// ============================================================================

static bool     reedLastRawHigh       = false;
static bool     reedStableHigh        = false;
static uint32_t reedLastDebounceMs    = 0;

static uint16_t reedPressCount        = 0;
static uint32_t reedLastPressMs       = 0;

void reedSwitchInit() {
  pinMode(REED_SWITCH_PIN, INPUT_PULLUP);
  bool initialHigh   = (digitalRead(REED_SWITCH_PIN) == HIGH);
  reedLastRawHigh    = initialHigh;
  reedStableHigh     = initialHigh;
  reedLastDebounceMs = millis();
  reedPressCount     = 0;
  reedLastPressMs    = 0;

  Serial.printf("[Reed] GPIO %d 初始化完成（常態短路=LOW / 按壓斷路=HIGH，目前=%s）\n",
                REED_SWITCH_PIN, initialHigh ? "HIGH(斷路)" : "LOW(短路)");
}

void reedSwitchResetCombo() {
  reedPressCount  = 0;
  reedLastPressMs = 0;
}

static void handleReedPressEvent(uint32_t nowMs) {
  // 若距離上次按壓已超過 1 秒，先歸零重新起算
  if (reedPressCount > 0 && (nowMs - reedLastPressMs > REED_COMBO_TIMEOUT_MS)) {
    reedPressCount = 0;
  }

  reedPressCount++;
  reedLastPressMs = nowMs;

  if (reedPressCount <= REED_EFFECT1_AFTER) {
    // 第 1 ~ 10 次：送出一道流星燈流
    Serial.printf("[Reed] 按壓 #%u -> 送出一道流星燈流\n", (unsigned)reedPressCount);
    onReedTriggerMeteor();
  } else if (reedPressCount <= REED_EFFECT2_AFTER) {
    // 超過 10 次（第 11 ~ 20 次）：觸發效果一（奇偶交錯閃亮）
    onReedTriggerEffect1(reedPressCount);
  } else {
    // 超過 20 次（第 21 次起）：觸發效果二（0.2s 隨機淡入淡出）
    onReedTriggerEffect2(reedPressCount);
  }
}

void reedSwitchTick() {
  const uint32_t nowMs = millis();

  // 1. 檢查連按超時（距上次按壓超過 1 秒 -> 歸零並停止效果一／二）
  if (reedPressCount > 0 && (nowMs - reedLastPressMs > REED_COMBO_TIMEOUT_MS)) {
    reedPressCount  = 0;
    reedLastPressMs = 0;
    onReedComboTimeout();
  }

  // 2. 讀取磁簧電位並做 25ms 防彈跳
  const bool rawHigh = (digitalRead(REED_SWITCH_PIN) == HIGH);
  if (rawHigh != reedLastRawHigh) {
    reedLastRawHigh    = rawHigh;
    reedLastDebounceMs = nowMs;
  }

  if (nowMs - reedLastDebounceMs >= REED_DEBOUNCE_MS) {
    if (rawHigh != reedStableHigh) {
      reedStableHigh = rawHigh;
      // 常態短路 (LOW) -> 按壓斷路 (HIGH) 視為一次有效按壓
      if (reedStableHigh) {
        handleReedPressEvent(nowMs);
      }
    }
  }
}
