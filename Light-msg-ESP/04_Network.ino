// ============================================================================
// 04_Network.ino - 開機 1 分鐘等 Wi-Fi 機、Pin 2 聯網燈、W5500 自動重連 DHCP
//
// 重點策略：
//   1. 第一次開機於 setup() 先等 60 秒（NET_ROUTER_WARMUP_MS）讓 Wi-Fi 機開機完成，
//      等待期間不阻擋動畫，Pin 2 持續快速閃爍且 30 顆郵筒已順暢跑常態流星燈流。
//   2. Pin 2 狀態燈：
//      - 尚未聯網（等待開機 / 未取 DHCP / 尚未連上 Socket.IO Server）：快速閃爍 (120ms)
//      - 正常聯網（W5500 就緒且 Socket.IO 連線成功）：保持 HIGH 常亮
//   3. 背景重試不卡頓動畫：LinkOFF 時 0ms 立即跳過，不阻塞 Core 1 燈流更新。
// ============================================================================

static bool     networkReady       = false;
static bool     networkHasDhcp     = false;
static bool     w5500SpiInited     = false;
static uint32_t lastDhcpRetryMs    = 0;
static bool     forceDhcpRetryFlag = false;

static bool     statusLedOn        = false;
static uint32_t lastStatusBlinkMs  = 0;

// ----------------------------------------------------------------------------
// ESP32 Pin 2 內建指示燈控制（未聯網快速閃爍 / 聯網完成常亮 HIGH）
// ----------------------------------------------------------------------------
void statusLedInit() {
  pinMode(STATUS_LED_PIN, OUTPUT);
  statusLedOn       = false;
  lastStatusBlinkMs = millis();
  digitalWrite(STATUS_LED_PIN, LOW);
}

void statusLedTick() {
  const bool fullyOnline = networkReady && isSocketIoConnected();
  if (fullyOnline) {
    if (!statusLedOn) {
      statusLedOn = true;
      digitalWrite(STATUS_LED_PIN, HIGH);
    }
    return;
  }

  const uint32_t nowMs = millis();
  if (nowMs - lastStatusBlinkMs >= STATUS_LED_BLINK_MS) {
    lastStatusBlinkMs = nowMs;
    statusLedOn = !statusLedOn;
    digitalWrite(STATUS_LED_PIN, statusLedOn ? HIGH : LOW);
  }
}

// 非阻塞風格的 setup() 等待輔助：等待期間持續維持 Pin 2 快閃、磁簧互動與 125 FPS 燈流
static void serviceLoopWhileWaiting(uint32_t waitMs) {
  uint32_t startMs = millis();
  while (millis() - startMs < waitMs) {
    statusLedTick();
    reedSwitchTick();
    animationsTick();
    delay(2);
  }
}

bool isNetworkReady() {
  return networkReady;
}

void networkRequestDhcpRetry() {
  forceDhcpRetryFlag = true;
}

static void ensureW5500SpiInit() {
  if (!w5500SpiInited) {
    SPI.begin(W5500_SCK_PIN, W5500_MISO_PIN, W5500_MOSI_PIN, W5500_CS_PIN);
    w5500SpiInited = true;
  }
  Ethernet.init(W5500_CS_PIN);
}

// ----------------------------------------------------------------------------
// 第一次開機等待 1 分鐘讓 Wi-Fi 機開機（等待期間 Pin 2 快閃、燈流照常運作）
// ----------------------------------------------------------------------------
void networkWaitForRouterBoot() {
  Serial.printf("[W5500] 第一次開機：先等待 %lu 秒讓 Wi-Fi 機開機完成...\n",
                (unsigned long)(NET_ROUTER_WARMUP_MS / 1000UL));
  uint32_t startMs   = millis();
  uint32_t lastPrint = 999;

  while (millis() - startMs < NET_ROUTER_WARMUP_MS) {
    statusLedTick();
    reedSwitchTick();
    animationsTick();

    uint32_t remainSec = (NET_ROUTER_WARMUP_MS - (millis() - startMs) + 999UL) / 1000UL;
    if (remainSec != lastPrint && (remainSec % 10 == 0 || remainSec <= 5)) {
      lastPrint = remainSec;
      Serial.printf("[W5500] 等待 Wi-Fi 機開機中，剩餘 %lu 秒...\n",
                    (unsigned long)remainSec);
    }
    delay(2);
  }

  Serial.println("[W5500] 1 分鐘等待結束，開始執行 W5500 聯網動作！");
}

static bool tryBringUpW5500(uint32_t dhcpTimeoutMs, bool waitForLinkUp) {
  ensureW5500SpiInit();
  serviceLoopWhileWaiting(80);

  if (waitForLinkUp) {
    uint32_t linkStart = millis();
    while (Ethernet.linkStatus() == LinkOFF && (millis() - linkStart < NET_LINK_WAIT_MS)) {
      serviceLoopWhileWaiting(50);
    }
  }

  if (Ethernet.hardwareStatus() == EthernetNoHardware) {
    Serial.println("[W5500] 尚未偵測到 W5500 晶片（將於背景持續重試）");
    return false;
  }

  if (Ethernet.linkStatus() == LinkOFF) {
    Serial.println("[W5500] 尚未偵測到乙太網連線 (LinkOFF)，將於背景持續重試...");
    return false;
  }

  Serial.println("[W5500] LinkON！正在透過 DHCP 取得 IP...");
  if (Ethernet.begin(W5500_MAC, dhcpTimeoutMs, 1000) != 0) {
    networkReady       = true;
    networkHasDhcp     = true;
    forceDhcpRetryFlag = false;
    Serial.println("[W5500] DHCP 取得 IP 成功！");
    Serial.print("[W5500] 本機 IP 位址: ");
    Serial.println(Ethernet.localIP());
    Serial.print("[W5500] 預設閘道 (Gateway): ");
    Serial.println(Ethernet.gatewayIP());
    Serial.print("[W5500] DNS 伺服器: ");
    Serial.println(Ethernet.dnsServerIP());
    return true;
  }

  Serial.println("[W5500] DHCP 逾時，先暫用備用靜態 IP（背景每 10 秒自動重試 DHCP）...");
  Ethernet.begin(W5500_MAC, W5500_LOCAL_IP, W5500_DNS, W5500_GATEWAY, W5500_SUBNET);
  networkReady   = true;
  networkHasDhcp = false;
  return false;
}

void networkInit() {
  Serial.printf("[W5500] SPI 喚醒緩衝 %u ms (CS=%d)...\n",
                NET_COLD_BOOT_WAIT_MS, W5500_CS_PIN);
  serviceLoopWhileWaiting(NET_COLD_BOOT_WAIT_MS);

  for (uint8_t attempt = 1; attempt <= NET_INIT_MAX_RETRIES; attempt++) {
    Serial.printf("[W5500] 第 %u/%u 次初始化嘗試...\n", attempt, NET_INIT_MAX_RETRIES);
    if (tryBringUpW5500(4000, true)) {
      lastDhcpRetryMs = millis();
      return;
    }
    if (attempt < NET_INIT_MAX_RETRIES) {
      serviceLoopWhileWaiting(600);
    }
  }

  lastDhcpRetryMs = millis();
  Serial.println("[W5500] 開機階段尚未完成 DHCP，將維持常態燈流並於背景每 10 秒自動重試！");
}

void networkTick() {
  if (networkReady && networkHasDhcp) {
    Ethernet.maintain();
  }

  if (networkReady && Ethernet.linkStatus() == LinkOFF) {
    if (networkHasDhcp) {
      Serial.println("[W5500] 偵測到網路線斷開 (LinkOFF)，Pin 2 恢復快閃並等待重連...");
    }
    networkReady   = false;
    networkHasDhcp = false;
  }

  bool needRetry = (!networkReady) || (!networkHasDhcp) || forceDhcpRetryFlag;
  if (needRetry && (millis() - lastDhcpRetryMs >= NET_BG_RETRY_DHCP_MS)) {
    lastDhcpRetryMs = millis();

    // 若根本未插線或無 PHY Link，快速檢查後直接跳過，完全不卡頓燈流動畫
    ensureW5500SpiInit();
    if (Ethernet.hardwareStatus() == EthernetNoHardware ||
        Ethernet.linkStatus() == LinkOFF) {
      return;
    }

    Serial.println("[W5500] 偵測到 LinkON，背景自動重試 DHCP...");
    if (tryBringUpW5500(3000, false)) {
      socketIoNotifyNetworkRecovered();
    }
  }
}
