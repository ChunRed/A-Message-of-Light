// ============================================================================
// 02_HardwarePWM.ino - 雙 MCP23017 驅動 + Core 0 獨立 150Hz 高解析線性軟體 PWM
//
// 針對高幀率流星尾翼與低亮區柔順度優化：
//   1. 150 Hz 固定週期 (6667 us) + 內部 12-bit 精度 (0..4080 = 0.00..255.00 PWM)，
//      搭配 Core 1 125 FPS 動畫更新，流星滑動與全體淡入淡出皆無卡頓、無閃爍。
//   2. 相同底亮 (30 PWM) 的燈珠會自動合併成單次 I2C 寫入，匯流排負載極低；
//      流星尾翼與低亮區以 35us 精細合併保留滑順漸層。
//   3. 釘選於 Core 0 獨立 FreeRTOS 任務執行，與 Core 1 上的 W5500 網路完全隔離。
// ============================================================================

static const uint8_t MCP_REG_IODIRA = 0x00;
static const uint8_t MCP_REG_IODIRB = 0x01;
static const uint8_t MCP_REG_IOCON  = 0x0A;
static const uint8_t MCP_REG_OLATA  = 0x14;

// 高解析 PWM 比例：16 單位 = 1.0 PWM，4080 = 255.0 PWM (全亮)
static const uint16_t PWM_SUB_SCALE = 16;
static const uint16_t PWM_MAX_RAW   = 255U * PWM_SUB_SCALE; // 4080

// 30 通道即時高解析目標亮度緩衝區（0..4080）
volatile uint16_t ledPwmRaw[NUM_LEDS] = {0};

static const uint32_t PWM_PERIOD_US      = 6667; // 150 Hz 固定週期 (us)
static const uint32_t MIN_PULSE_US       = 45;   // 最短單次硬體脈波 (~1.72 PWM)
static const uint32_t LOW_ZONE_LIMIT_US  = 500;  // ~19 PWM 以下視為低亮精細區
static const uint32_t LOW_EDGE_MERGE_US  = 30;   // 低亮區細緻合併門檻
static const uint32_t HIGH_EDGE_MERGE_US = 40;   // 流星與中高亮區保持細膩漸層

static const uint16_t MIN_PULSE_RAW      = (uint16_t)(((uint32_t)MIN_PULSE_US * PWM_MAX_RAW) / PWM_PERIOD_US);
static const uint16_t SUB_MIN_HALF_RAW   = MIN_PULSE_RAW / 2;

static bool         mcpOnline[2]   = { false, false };
static uint16_t     mcpLastMask[2] = { 0xFFFF, 0xFFFF };
static TaskHandle_t pwmTaskHandle  = NULL;

struct PwmOffEvent {
  uint32_t offUs;
  uint16_t clearMask[2]; // [0]=chip 0x20 (lo=PortA, hi=PortB), [1]=chip 0x21
};

static bool mcpWriteReg(uint8_t addr, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

static bool mcpWriteRawPorts(uint8_t addr, uint8_t portA, uint8_t portB) {
  Wire.beginTransmission(addr);
  Wire.write(MCP_REG_OLATA);
  Wire.write(portA);
  Wire.write(portB);
  return Wire.endTransmission() == 0;
}

static inline void writeMcpChipMask(uint8_t chipIdx, uint16_t logicalOnMask) {
  if (!mcpOnline[chipIdx]) return;
  if (logicalOnMask == mcpLastMask[chipIdx]) return;

  uint16_t hwMask = LED_ACTIVE_HIGH
                      ? logicalOnMask
                      : (uint16_t)(~logicalOnMask);
  uint8_t portA = (uint8_t)(hwMask & 0xFF);
  uint8_t portB = (uint8_t)((hwMask >> 8) & 0xFF);

  mcpWriteRawPorts(MCP_ADDRS[chipIdx], portA, portB);
  mcpLastMask[chipIdx] = logicalOnMask;
}

static bool initSingleMcp23017(uint8_t chipIdx) {
  uint8_t addr = MCP_ADDRS[chipIdx];

  // 1. 確保 BANK=0, SEQOP=0（連續寫入 OLATA -> OLATB）
  if (!mcpWriteReg(addr, MCP_REG_IOCON, 0x00)) {
    return false;
  }

  // 2. 先輸出全滅電位再設為 OUTPUT，防止上電瞬間誤閃
  uint8_t offByte = LED_ACTIVE_HIGH ? 0x00 : 0xFF;
  if (!mcpWriteRawPorts(addr, offByte, offByte)) {
    return false;
  }

  // 3. Port A & Port B 全部設為輸出（0 = Output）
  if (!mcpWriteReg(addr, MCP_REG_IODIRA, 0x00)) return false;
  if (!mcpWriteReg(addr, MCP_REG_IODIRB, 0x00)) return false;

  mcpLastMask[chipIdx] = 0x0000;
  return true;
}

// 精準等待至本週期的目標微秒時刻（剩餘 >= 1.5ms 時讓出 Core 0 餵狗）
static void waitUntilCycleUs(int64_t cycleStartUs, uint32_t targetUs) {
  while (true) {
    int64_t elapsed = esp_timer_get_time() - cycleStartUs;
    if (elapsed >= (int64_t)targetUs) break;

    int64_t remaining = (int64_t)targetUs - elapsed;
    if (remaining >= 1500) {
      vTaskDelay(1);
    } else if (remaining > 20) {
      delayMicroseconds((uint32_t)(remaining - 10));
    }
  }
}

// Core 0 專屬 150Hz 雙 MCP23017 高解析事件驅動線性軟體 PWM 任務
static void pwmCore0Task(void *pvParameters) {
  (void)pvParameters;

  PwmOffEvent events[NUM_LEDS];
  uint32_t frameCounter = 0;

  while (true) {
    int64_t cycleStartUs = esp_timer_get_time();
    uint8_t frameParity = (uint8_t)(frameCounter & 1U);
    frameCounter++;

    uint16_t onMask[2] = { 0x0000, 0x0000 };
    uint8_t rawCount = 0;

    // 1. 原子快照本週期 30 顆 LED 的高解析亮度 (0..4080)
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
      uint16_t raw = ledPwmRaw[i];
      if (raw < SUB_MIN_HALF_RAW) {
        continue;
      }

      uint32_t offUs = 0;
      if (raw < MIN_PULSE_RAW) {
        // 極低亮過渡帶：隔幀輸出最短脈波 (75Hz，無閃爍)
        if (((i + frameParity) & 1U) != 0) {
          continue;
        }
        offUs = MIN_PULSE_US;
      } else if (raw < PWM_MAX_RAW) {
        offUs = ((uint32_t)raw * PWM_PERIOD_US) / PWM_MAX_RAW;
        if (offUs < MIN_PULSE_US) offUs = MIN_PULSE_US;
      }

      const LedPinMap &m = LED_MAP[i];
      uint16_t bitMask = (uint16_t)(1U << (m.port * 8 + m.bit));
      onMask[m.chip] |= bitMask;

      if (raw < PWM_MAX_RAW) {
        events[rawCount].offUs = offUs;
        events[rawCount].clearMask[0] = (m.chip == 0) ? bitMask : 0;
        events[rawCount].clearMask[1] = (m.chip == 1) ? bitMask : 0;
        rawCount++;
      }
    }

    // 2. 依關閉時間由小到大做插入排序（最多 30 筆）
    for (uint8_t i = 1; i < rawCount; i++) {
      PwmOffEvent key = events[i];
      int8_t j = (int8_t)i - 1;
      while (j >= 0 && events[j].offUs > key.offUs) {
        events[j + 1] = events[j];
        j--;
      }
      events[j + 1] = key;
    }

    // 3. 合併相近時間的關閉事件（相同底亮 30 PWM 一次合併關閉）
    uint8_t mergedCount = 0;
    for (uint8_t i = 0; i < rawCount; i++) {
      uint32_t mergeWin = (events[i].offUs < LOW_ZONE_LIMIT_US)
                            ? LOW_EDGE_MERGE_US
                            : HIGH_EDGE_MERGE_US;
      if (mergedCount > 0 &&
          (events[i].offUs - events[mergedCount - 1].offUs) <= mergeWin) {
        events[mergedCount - 1].clearMask[0] |= events[i].clearMask[0];
        events[mergedCount - 1].clearMask[1] |= events[i].clearMask[1];
      } else {
        events[mergedCount++] = events[i];
      }
    }

    // 4. 週期起點：一次開啟兩片 MCP23017 上所有需點亮的 LED
    uint16_t currentMask[2] = { onMask[0], onMask[1] };
    writeMcpChipMask(0, currentMask[0]);
    writeMcpChipMask(1, currentMask[1]);

    // 5. 依序於各關閉時間點熄滅對應 LED（僅寫入有變化的晶片）
    for (uint8_t i = 0; i < mergedCount; i++) {
      waitUntilCycleUs(cycleStartUs, events[i].offUs);
      if (events[i].clearMask[0]) {
        currentMask[0] &= (uint16_t)(~events[i].clearMask[0]);
        writeMcpChipMask(0, currentMask[0]);
      }
      if (events[i].clearMask[1]) {
        currentMask[1] &= (uint16_t)(~events[i].clearMask[1]);
        writeMcpChipMask(1, currentMask[1]);
      }
    }

    // 6. 等待本 150Hz 週期結束（期間會自動透過 vTaskDelay(1) 餵狗）
    waitUntilCycleUs(cycleStartUs, PWM_PERIOD_US);
  }
}

void hardwarePwmInit() {
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.setTimeOut(50);
  Wire.setClock(I2C_CLOCK_HZ);

  for (uint8_t c = 0; c < 2; c++) {
    mcpOnline[c] = initSingleMcp23017(c);
    Serial.printf("[MCP23017] 0x%02X: %s\n",
                  MCP_ADDRS[c], mcpOnline[c] ? "OK" : "NOT FOUND");
  }

  for (uint8_t i = 0; i < NUM_LEDS; i++) {
    ledPwmRaw[i] = 0;
  }

  // 將雙 MCP23017 150Hz 線性軟體 PWM 任務釘選於 Core 0（loop + W5500 執行於 Core 1）
  xTaskCreatePinnedToCore(
    pwmCore0Task,
    "MCP_DualPWM",
    4096,
    NULL,
    2,
    &pwmTaskHandle,
    0
  );

  Serial.printf("[PWM] Core 0 雙 MCP23017 150Hz 高解析軟 PWM 已啟動 (I2C %lu Hz)\n",
                (unsigned long)I2C_CLOCK_HZ);
}

void setLedPwmFloat(uint8_t ch, float pwm) {
  if (ch >= NUM_LEDS) return;
  float clamped = constrain(pwm, 0.0f, 255.0f);
  uint16_t raw = (uint16_t)lroundf(clamped * (float)PWM_SUB_SCALE);
  if (raw > PWM_MAX_RAW) raw = PWM_MAX_RAW;
  ledPwmRaw[ch] = raw;
}

void setLedPwm(uint8_t ch, uint8_t pwm) {
  if (ch < NUM_LEDS) {
    ledPwmRaw[ch] = (uint16_t)pwm * PWM_SUB_SCALE;
  }
}

void setAllLedsPwm(uint8_t pwm) {
  uint16_t raw = (uint16_t)pwm * PWM_SUB_SCALE;
  for (uint8_t i = 0; i < NUM_LEDS; i++) {
    ledPwmRaw[i] = raw;
  }
}

void clearAllLeds() {
  setAllLedsPwm(0);
}
