#include <Wire.h>
#include <SPI.h>
#include <Ethernet.h>
#include <math.h>

// ============================================================================
// 一則光的訊息 (Light-msg-ESP) — ESP32 30-CH 郵筒燈控與 W5500 Socket.IO 多分頁韌體
//
// Arduino IDE 分頁架構總覽：
//   - Light-msg-ESP.ino : 主程式進入點 (setup / loop)
//   - 01_Config.ino     : I2C / MCP23017 (0x20, 0x21)、30-CH 腳位表、5 郵筒通道、
//                         Pin 2 聯網指示燈、W5500 網路、Socket.IO 與動畫參數
//   - 02_HardwarePWM.ino: 雙 MCP23017 驅動 + Core 0 獨立 150Hz 高解析線性軟體 PWM
//   - 03_Animations.ino : 常態底亮 30 + 每 5~15 秒流星帶尾翼滑過 (最高 210)、
//                         收到 esp-msg 光訊 -> 目標郵筒呼吸 -> 全體快亮 210 ->
//                         正常速度淡出至 30 -> 回到常態燈流
//   - 04_Network.ino    : 開機先等 1 分鐘讓 Wi-Fi 機開機、Pin 2 聯網狀態燈、
//                         W5500 初始化與不卡頓背景自動重連 DHCP
//   - 05_SocketIO.ino   : W5500 原生 RFC 6455 WebSocket + Socket.IO v4 監聽 'esp-msg'
//   - 06_ReedSwitch.ino : Pin 14 磁簧開關（常閉短路／按壓斷路）防彈跳、連按計數與 1 秒歸零
// ============================================================================

void setup() {
  Serial.begin(115200);
  delay(100);
  randomSeed((uint32_t)esp_random());

  printStartupBanner();

  // 1. 初始化 Pin 2 內建狀態指示燈（未聯網時快速閃爍，聯網成功後常亮 HIGH）
  statusLedInit();

  // 2. 初始化雙 MCP23017 (0x20, 0x21) 並於 Core 0 啟動 150Hz 獨立線性軟體 PWM
  hardwarePwmInit();

  // 3. 初始化動畫狀態機與 Pin 14 磁簧開關（上電立即呈現流暢常態燈流與實體互動）
  animationsInit();
  reedSwitchInit();

  // 4. 第一次開機先等待 1 分鐘讓 Wi-Fi 機開機完成（期間 Pin 2 快閃、燈光與磁簧皆正常運作）
  networkWaitForRouterBoot();

  // 5. 初始化 W5500 有線乙太網與 Socket.IO v4 連線
  networkInit();
  socketIoInit();
}

void loop() {
  // 1. 更新 Pin 2 內建指示燈（未聯網快閃 / 聯網成功常亮 HIGH）
  statusLedTick();

  // 2. 維護 W5500 DHCP 租約與背景自動重連
  networkTick();

  // 3. 維護 Socket.IO v4 連線並持續監聽 'esp-msg' 事件
  socketIoTick();

  // 4. 偵測 Pin 14 磁簧開關按壓、累積次數與 1 秒超時歸零
  reedSwitchTick();

  // 5. 更新燈光狀態機與 125 FPS 高幀率動畫（實際 PWM 輸出由 Core 0 獨立執行）
  animationsTick();
}
