// ============================================================================
// 01_Config.ino - 硬體腳位、雙 MCP23017 30-CH 對應表、W5500 網路與動畫參數
// ============================================================================

// ----------------------------------------------------------------------------
// 1. I2C、雙 MCP23017 與 ESP32 內建指示燈設定
// ----------------------------------------------------------------------------
#define I2C_SDA_PIN    21
#define I2C_SCL_PIN    22
#define I2C_CLOCK_HZ   800000    // MCP23017 最高支援 1.7MHz（若長線干擾可改 400000）

#define STATUS_LED_PIN  2        // ESP32 內建 LED：未聯網快速閃爍，聯網成功後保持 HIGH 常亮
static const uint16_t STATUS_LED_BLINK_MS = 120; // 未聯網快閃切換間隔 (120ms)

// 磁簧開關腳位（接於 GPIO 14 與 GND，採 INPUT_PULLUP：平常短路=LOW，按壓斷路=HIGH）
#define REED_SWITCH_PIN 14
static const uint16_t REED_DEBOUNCE_MS      = 25;     // 防彈跳時間 (25ms，支援快速連按)
static const uint32_t REED_COMBO_TIMEOUT_MS = 1000UL; // 兩次按壓間隔超過 1 秒則歸零停止效果
static const uint16_t REED_EFFECT1_AFTER    = 10;     // 累積次數 > 10（第 11 次起）進入效果一
static const uint16_t REED_EFFECT2_AFTER    = 20;     // 累積次數 > 20（第 21 次起）進入效果二

static const uint8_t MCP_ADDR_1   = 0x20;
static const uint8_t MCP_ADDR_2   = 0x21;
static const uint8_t MCP_ADDRS[2] = { MCP_ADDR_1, MCP_ADDR_2 };

// MOSFET 驅動極性：N-MOS 低邊驅動通常 HIGH 點亮；若為低電位觸發請改為 false
static const bool LED_ACTIVE_HIGH = true;

// ----------------------------------------------------------------------------
// 2. W5500 乙太網 SPI 腳位與網路設定（VSPI 預設腳位，避開 I2C 21/22）
// ----------------------------------------------------------------------------
#define W5500_SCK_PIN  18
#define W5500_MISO_PIN 19
#define W5500_MOSI_PIN 23
#define W5500_CS_PIN   5

byte W5500_MAC[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x4C, 0x01 };

// 無 DHCP 時的備用靜態固定 IP（背景仍會每 10 秒自動重試 DHCP）
IPAddress W5500_LOCAL_IP(192, 168, 1, 21);
IPAddress W5500_GATEWAY(192, 168, 1, 1);
IPAddress W5500_SUBNET(255, 255, 255, 0);
IPAddress W5500_DNS(8, 8, 8, 8);

const uint32_t NET_ROUTER_WARMUP_MS  = 60000UL; // 第一次開機先等 60 秒讓 Wi-Fi 機開機
const uint16_t NET_COLD_BOOT_WAIT_MS = 1200;    // W5500 SPI 喚醒緩衝
const uint8_t  NET_INIT_MAX_RETRIES  = 3;       // 開機初始化最多重試次數
const uint16_t NET_LINK_WAIT_MS      = 2500;    // 開機等待 PHY Link Up 逾時
const uint32_t NET_BG_RETRY_DHCP_MS  = 10000;   // 背景自動重試 DHCP 間隔 (10 秒)

// ----------------------------------------------------------------------------
// 3. Socket.IO v4 伺服器設定（AWS Elastic Beanstalk Port 80）
// ----------------------------------------------------------------------------
const char*    SOCKET_HOST         = "light-msg-env.eba-yxa2kk5q.us-east-1.elasticbeanstalk.com";
const uint16_t SOCKET_PORT         = 80;
const char*    SOCKET_PATH         = "/socket.io/?EIO=4&transport=websocket";
const char*    SOCKET_EVENT_NAME   = "esp-msg";
const uint32_t SOCKET_RECONNECT_MS = 3000;

// ----------------------------------------------------------------------------
// 4. 30 通道實體 LED 腳位查表（0-based index 0..29 對應實體 CH.01..CH.30）
//    - MCP23017 #1 (0x20): A0..A7 -> LED  1.. 8, B0..B7 -> LED  9..16
//    - MCP23017 #2 (0x21): A0..A6 -> LED 17..23, B0..B6 -> LED 24..30 (A7/B7 不用)
// ----------------------------------------------------------------------------
static const uint8_t NUM_LEDS = 30;

struct LedPinMap {
  uint8_t chip; // 0 = MCP #1 (0x20), 1 = MCP #2 (0x21)
  uint8_t port; // 0 = Port A (GPA),  1 = Port B (GPB)
  uint8_t bit;  // 0..7
};

static const LedPinMap LED_MAP[NUM_LEDS] = {
  // MCP23017 #1 (0x20) — Port A: A0..A7 -> LED 1..8
  {0, 0, 0}, {0, 0, 1}, {0, 0, 2}, {0, 0, 3},
  {0, 0, 4}, {0, 0, 5}, {0, 0, 6}, {0, 0, 7},
  // MCP23017 #1 (0x20) — Port B: B0..B7 -> LED 9..16
  {0, 1, 0}, {0, 1, 1}, {0, 1, 2}, {0, 1, 3},
  {0, 1, 4}, {0, 1, 5}, {0, 1, 6}, {0, 1, 7},
  // MCP23017 #2 (0x21) — Port A: A0..A6 -> LED 17..23 (A7 保留不用)
  {1, 0, 0}, {1, 0, 1}, {1, 0, 2}, {1, 0, 3},
  {1, 0, 4}, {1, 0, 5}, {1, 0, 6},
  // MCP23017 #2 (0x21) — Port B: B0..B6 -> LED 24..30 (B7 保留不用)
  {1, 1, 0}, {1, 1, 1}, {1, 1, 2}, {1, 1, 3},
  {1, 1, 4}, {1, 1, 5}, {1, 1, 6},
};

// 5 座觀眾 QR 橘色郵筒對應的 0-based 通道索引（對應實體 CH.06, 09, 17, 23, 27）
static const uint8_t MAILBOX_COUNT = 5;
static const uint8_t MAILBOX_CH[MAILBOX_COUNT] = { 5, 8, 16, 22, 26 };

// ----------------------------------------------------------------------------
// 5. 動畫與特效時間參數（高幀率 125 FPS）
// ----------------------------------------------------------------------------
static const uint16_t ANIM_UPDATE_INTERVAL_MS = 8;    // 125 FPS 高幀率更新，流暢無卡頓

// 可選：開機是否先執行一次「9 秒逐一點亮再熄滅」硬體自檢（true=開機先跑 9 秒測試）
static const bool     ENABLE_BOOT_TEST_9S     = false;
static const uint32_t BOOT_CYCLE_DURATION_MS  = 9000UL;
static const uint8_t  BOOT_TOTAL_STEPS        = NUM_LEDS * 2;
static const uint32_t BOOT_STEP_DURATION_MS   = BOOT_CYCLE_DURATION_MS / BOOT_TOTAL_STEPS;
static const uint8_t  BOOT_TEST_ON_PWM        = 120;

// 常態流星帶尾翼燈流參數（亮度 50 ~ 250；平常維持底亮 50，自動流星滑過峰值 250）
static const uint8_t  AMBIENT_BASE_PWM          = 50;      // 常態維持底亮（50）
static const uint8_t  AMBIENT_PEAK_PWM          = 250;     // 常態流星最前端峰值亮度（250）

// 磁簧按壓（次數 1~10）觸發之流星燈流參數（亮度 0 ~ 250，全暗背景高對比滑過）
static const uint8_t  REED_METEOR_BASE_PWM      = 0;       // 磁簧流星底亮（0）
static const uint8_t  REED_METEOR_PEAK_PWM      = 250;     // 磁簧流星最前端峰值亮度（250）

static const uint32_t METEOR_INTERVAL_MIN_MS    = 2000UL;  // 流星最短間隔
static const uint32_t METEOR_INTERVAL_MAX_MS    = 10000UL; // 流星最長間隔
static const uint32_t METEOR_FIRST_DELAY_MS     = 1000UL;  // 剛開機第一顆流星提前出現
static const uint32_t METEOR_DURATION_MS        = 2500UL;  // 單顆流星含尾翼橫跨 30 燈總耗時
static const float    METEOR_TAIL_LEN           = 9.5f;    // 流星尾翼長度
static const float    METEOR_HEAD_LEAD_FEATHER  = 0.85f;   // 流星最前端柔化寬度（消除格狀跳動）
static const float    METEOR_TAIL_DECAY_GAMMA   = 2.2f;    // 尾翼亮度遞減曲線（數值越大尾巴收斂越俐落）

// 收到 esp-msg 後的 30-CH 光訊燈流參數（精簡版：1 趟光流 -> 郵筒呼吸 6s -> 全體 255 -> 2s 淡出至 50）
static const uint8_t  STREAM_PASS_COUNT        = 1;        // 1 趟光流由 CH.01 -> CH.30
static const uint32_t PASS_DURATION_MS         = 3900UL;   // 單趟 30 取樣橫跨 30 燈時間 (3.9s)
static const uint32_t PASS_STRIDE_MS           = 2500UL;   // （單趟時不使用重疊間距）
static const uint32_t BREATH_PERIOD_MS         = 2600UL;   // 目標郵筒呼吸週期
static const uint32_t BREATH_FADE_IN_MS        = 1400UL;   // 目標郵筒平滑淡入時間
static const uint32_t ALL_PASSES_END_MS        = (STREAM_PASS_COUNT - 1) * PASS_STRIDE_MS + PASS_DURATION_MS; // 3900ms

// 收到訊號後的結尾轉場（總長約 13.1 秒）：
//   1 趟光流 (3.9s) -> 目標郵筒呼吸 (6.0s) -> 全體 fade in 至 255 (1.0s) -> 峰值停頓 (0.18s) -> fade out 至 50 (2.0s) -> 回到常態
static const uint8_t  MSG_OUTRO_PEAK_PWM       = 255;                  // 結尾全體亮起峰值（255）
static const uint32_t MSG_BREATH_HOLD_MS       = 6000UL;               // 目標郵筒呼吸 6 秒
static const uint32_t MSG_OUTRO_FADE_IN_MS     = 1000UL;               // 全體 fade in 至 255 (1.0s)
static const uint32_t MSG_OUTRO_PEAK_HOLD_MS   = 180UL;                // 255 峰值短暫停頓 (0.18s)
static const uint32_t MSG_OUTRO_FADE_OUT_MS    = 2000UL;               // fade out 至常態底亮 50 (2.0s)
static const uint32_t MSG_BREATH_END_MS        = ALL_PASSES_END_MS + MSG_BREATH_HOLD_MS;
static const uint32_t MSG_OUTRO_PEAK_START_MS  = MSG_BREATH_END_MS + MSG_OUTRO_FADE_IN_MS;
static const uint32_t MSG_OUTRO_FADEOUT_MS     = MSG_OUTRO_PEAK_START_MS + MSG_OUTRO_PEAK_HOLD_MS;
static const uint32_t MSG_TOTAL_DURATION_MS    = MSG_OUTRO_FADEOUT_MS + MSG_OUTRO_FADE_OUT_MS;

// 磁簧開關效果一（奇數 / 偶數交錯閃亮：快速亮起至 255 + 流暢漸暗）
static const uint8_t  EFFECT1_PEAK_PWM         = 255;
static const uint8_t  EFFECT1_FLOOR_PWM        = 0;
static const uint32_t EFFECT1_FADE_IN_MS       = 60UL;  // 快速亮起 (60ms)
static const uint32_t EFFECT1_FADE_OUT_MS      = 500UL; // 流暢緩慢漸暗 (500ms)

// 磁簧開關效果二（30 通道各自獨立快速亮起再 fade out，高頻隨機分配 0~50 或 15~255）
static const uint32_t EFFECT2_PERIOD_MIN_MS    = 110UL; // 單次閃爍最短週期 (0.11s，高頻俐落)
static const uint32_t EFFECT2_PERIOD_MAX_MS    = 160UL; // 單次閃爍最長週期 (0.16s，30 燈自然錯相)
static const uint32_t EFFECT2_ATTACK_MS        = 22UL;  // 快速亮起時間 (22ms)
static const uint8_t  EFFECT2_LOW_MIN_PWM      = 0;
static const uint8_t  EFFECT2_LOW_MAX_PWM      = 50;
static const uint8_t  EFFECT2_HIGH_MIN_PWM     = 15;
static const uint8_t  EFFECT2_HIGH_MAX_PWM     = 255;

// 磁簧效果結束後平滑接回常態底亮 30 的過渡時間
static const uint32_t REED_EXIT_BLEND_MS       = 450UL;

enum SystemState : uint8_t {
  STATE_BOOT_TEST_9S = 0, // 可選開機 9 秒逐一點亮再熄滅測試
  STATE_AMBIENT_FLOW,     // 裝置常態：底亮 30 + 每 5~15 秒（或磁簧單按）流星帶尾翼滑過 (峰值 210)
  STATE_MESSAGE_FLOW,     // 收到 esp-msg：30-CH 光流 -> 目標郵筒呼吸 -> 全體快亮 210 -> 淡出至 30 -> 回常態
  STATE_REED_EFFECT1,     // 磁簧連按 > 10 次：奇偶兩組交錯快速亮起、流暢漸暗
  STATE_REED_EFFECT2      // 磁簧連按 > 20 次：30 通道每 0.2s 隨機 0~50 / 15~230 快速淡入淡出
};

void printStartupBanner() {
  Serial.println();
  Serial.println("====================================================");
  Serial.println("  一則光的訊息 (Light-msg-ESP) 30-CH 郵筒燈控啟動");
  Serial.printf("  MCP23017 : 0x%02X (LED 1~16) & 0x%02X (LED 17~30)\n",
                MCP_ADDR_1, MCP_ADDR_2);
  Serial.printf("  Server   : http://%s:%u (event: %s)\n",
                SOCKET_HOST, SOCKET_PORT, SOCKET_EVENT_NAME);
  Serial.printf("  Ambient  : Base %u -> Meteor Peak %u (every %lu~%lus)\n",
                AMBIENT_BASE_PWM, AMBIENT_PEAK_PWM,
                (unsigned long)(METEOR_INTERVAL_MIN_MS / 1000UL),
                (unsigned long)(METEOR_INTERVAL_MAX_MS / 1000UL));
  Serial.printf("  BootWait : %lu s | Status LED: GPIO %d | Reed: GPIO %d (NC->Open)\n",
                (unsigned long)(NET_ROUTER_WARMUP_MS / 1000UL),
                STATUS_LED_PIN, REED_SWITCH_PIN);
  Serial.println("====================================================");
}
