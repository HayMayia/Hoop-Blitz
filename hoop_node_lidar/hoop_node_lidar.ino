/* =========================================================================
 * OVERDRIVE — HOOP BLITZ  |  NODE B: 30-Pin ESP32 Hoop Node  (COM3)
 * =========================================================================
 * ROLE: Mounted at the HOOP WING next to the ball-return chute.
 *   - TF-Luna LiDAR (UART Serial2 @115200, 9-byte frames + checksum)
 *     watching the net drop zone for a ball crossing BASKET_DIST_CM
 *   - Anti-double-count COOLDOWN_MS (rim rattle / net sway / hands never
 *     double-score)
 *   - Court-side 7-segment readout: "---" idle/countdown, live score in
 *     play, "End" at game over (TM1637 default / MAX7219 toggle, both
 *     drivers built-in — zero extra libraries)
 *   - ESP-NOW to Node A: score events + heartbeats; listens for state
 *     commands (IDLE / START_GAME / STOP_GAME / RESET / SUDDEN_DEATH) and
 *     STRICTLY ignores stray shots outside ACTIVE / SUDDEN_DEATH
 *
 * HARDWARE RULE: no 220 ohm resistors, no discrete LEDs, no new components.
 * ZERO delay() calls in loop(). Onboard LED flashes on every valid basket.
 *
 * Board: 30-pin ESP32 DevKit (USB -> COM3), Arduino core 3.x+
 * ========================================================================= */
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include "config.h"          // synced copy of ../config.h
#include "shared_protocol.h" // synced copy of ../shared_protocol.h

// --- TF-Luna I2C option (UART is the default build) ----------------------
#if defined(LIDAR_USE_I2C)
  #include <Wire.h>
#endif

/* =========================================================================
 * 7-SEGMENT DRIVER — built-in bit-bang wrappers (TM1637 / MAX7219)
 * Change SEG7_TM1637 / SEG7_MAX7219 in config.h. Pin edits: config.h only.
 * ========================================================================= */
static const uint8_t SEG7_FONT[] = {
  0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F, // 0-9
};
#define SEG_MINUS 0x40
#define SEG_BLANK 0x00
#define SEG_E     0x79
#define SEG_N     0x54
#define SEG_D     0x5E

static uint8_t g_segBuf[4] = {SEG_BLANK, SEG_BLANK, SEG_BLANK, SEG_BLANK};
static bool    g_segDirty  = true;

#if defined(SEG7_TM1637)
/* ---- TM1637: 2-wire, module has on-board resistors (no external parts) -- */
#define TM_CLK SEG7_CLK_PIN
#define TM_DIO SEG7_DIO_PIN

static void tmDelay() { delayMicroseconds(5); } // ~5 us half-period (no delay())

static void tmStart() {
  digitalWrite(TM_DIO, HIGH); digitalWrite(TM_CLK, HIGH); tmDelay();
  digitalWrite(TM_DIO, LOW);  tmDelay();
  digitalWrite(TM_CLK, LOW);  tmDelay();
}
static void tmStop() {
  digitalWrite(TM_DIO, LOW);  tmDelay();
  digitalWrite(TM_CLK, HIGH); tmDelay();
  digitalWrite(TM_DIO, HIGH); tmDelay();
}
static void tmWriteByte(uint8_t b) {
  for (uint8_t i = 0; i < 8; i++) {
    digitalWrite(TM_CLK, LOW);
    digitalWrite(TM_DIO, (b & 0x01) ? HIGH : LOW);
    tmDelay();
    b >>= 1;
    digitalWrite(TM_CLK, HIGH);
    tmDelay();
  }
  // ack clock
  digitalWrite(TM_CLK, LOW);
  pinMode(TM_DIO, INPUT_PULLUP);
  tmDelay();
  digitalWrite(TM_CLK, HIGH);
  tmDelay();
  digitalWrite(TM_CLK, LOW);
  pinMode(TM_DIO, OUTPUT);
  tmDelay();
}
static void seg7Begin() {
  pinMode(TM_CLK, OUTPUT);
  pinMode(TM_DIO, OUTPUT);
  digitalWrite(TM_CLK, HIGH);
  digitalWrite(TM_DIO, HIGH);
}
static void seg7Flush() {
  tmStart(); tmWriteByte(0x40); tmStop();             // auto-increment mode
  tmStart(); tmWriteByte(0xC0);                       // from register 0
  for (uint8_t i = 0; i < 4; i++) tmWriteByte(g_segBuf[i]);
  tmStop();
  tmStart(); tmWriteByte(0x88 | (SEG7_BRIGHTNESS & 0x07)); // display ON + brightness
  tmStop();
}

#elif defined(SEG7_MAX7219)
/* ---- MAX7219: 3-wire SPI-ish module (all resistors on-module) ----------- */
#define MX_DIN MAX7219_DIN
#define MX_CLK MAX7219_CLK
#define MX_CS  MAX7219_CS

static void mxSend(uint8_t addr, uint8_t data) {
  digitalWrite(MX_CS, LOW);
  for (int8_t i = 7; i >= 0; i--) {
    digitalWrite(MX_CLK, LOW);
    digitalWrite(MX_DIN, (addr >> i) & 1 ? HIGH : LOW);
    digitalWrite(MX_CLK, HIGH);
  }
  for (int8_t i = 7; i >= 0; i--) {
    digitalWrite(MX_CLK, LOW);
    digitalWrite(MX_DIN, (data >> i) & 1 ? HIGH : LOW);
    digitalWrite(MX_CLK, HIGH);
  }
  digitalWrite(MX_CS, HIGH);
}
static void seg7Begin() {
  pinMode(MX_DIN, OUTPUT);
  pinMode(MX_CLK, OUTPUT);
  pinMode(MX_CS,  OUTPUT);
  mxSend(0x0F, 0x00);                       // display test off
  mxSend(0x0B, 0x03);                       // scan digits 0..3
  mxSend(0x09, 0x00);                       // no BCD decode (raw segments)
  mxSend(0x0A, SEG7_BRIGHTNESS & 0x07);     // intensity
  mxSend(0x0C, 0x01);                       // shutdown off (normal op)
}
static void seg7Flush() {
  for (uint8_t i = 0; i < 4; i++) mxSend(0x01 + i, g_segBuf[3 - i]);
}
#else
  #error "Select SEG7_TM1637 or SEG7_MAX7219 in config.h"
#endif

static void seg7Set(const uint8_t s0, const uint8_t s1, const uint8_t s2, const uint8_t s3) {
  if (g_segBuf[0] != s0 || g_segBuf[1] != s1 || g_segBuf[2] != s2 || g_segBuf[3] != s3) {
    g_segBuf[0] = s0; g_segBuf[1] = s1; g_segBuf[2] = s2; g_segBuf[3] = s3;
    g_segDirty = true;
  }
}
static void seg7ShowDashes() { seg7Set(SEG_BLANK, SEG_MINUS, SEG_MINUS, SEG_MINUS); }
static void seg7ShowEnd()    { seg7Set(SEG_E, SEG_N, SEG_D, SEG_BLANK); }
static void seg7ShowBlank()  { seg7Set(SEG_BLANK, SEG_BLANK, SEG_BLANK, SEG_BLANK); }

static void seg7ShowNumber(int v) {
  if (v < 0)     v = 0;
  if (v > 9999)  v = 9999;
  uint8_t d[4];
  d[3] = SEG7_FONT[(v / 1000) % 10];
  d[2] = SEG7_FONT[(v / 100)  % 10];
  d[1] = SEG7_FONT[(v / 10)   % 10];
  d[0] = SEG7_FONT[v % 10];
  if (v < 1000) d[3] = SEG_BLANK;
  if (v < 100)  d[2] = SEG_BLANK;
  if (v < 10)   d[1] = SEG_BLANK;
  seg7Set(d[3], d[2], d[1], d[0]);   // left-to-right
}

/* =========================================================================
 * TF-Luna LiDAR frame parser (UART):  59 59 | DistL DistH | StrL StrH |
 * TempL TempH | Checksum   (checksum = sum of first 8 bytes & 0xFF)
 * ========================================================================= */
static uint8_t  g_frame[9];
static uint8_t  g_framePos = 0;
static uint16_t g_distCm   = 0;
static uint16_t g_strength = 0;
static uint32_t g_frameMs  = 0;   // last good frame (sensor health)
static uint32_t g_framesTotal = 0;

static void lidarChecksumAndParse() {
  uint8_t sum = 0;
  for (uint8_t i = 0; i < 8; i++) sum += g_frame[i];
  if (sum != g_frame[8]) return;                       // checksum fail -> drop
  uint16_t dist = (uint16_t)g_frame[2] | ((uint16_t)g_frame[3] << 8);
  uint16_t str  = (uint16_t)g_frame[4] | ((uint16_t)g_frame[5] << 8);
  if (dist == 0 || dist > 4000) return;                // out of TF-Luna range
  g_distCm    = dist;
  g_strength  = str;
  g_frameMs   = millis();
  g_framesTotal++;
}

static void lidarPoll() {
#if defined(LIDAR_USE_I2C)
  /* ---- I2C option (only built when LIDAR_USE_I2C is set in config.h) ----
   * TF-Luna I2C address 0x10: write register 0x00, read 3 bytes:
   *   dist_lo, dist_hi, temp.  ~10-100 Hz depending on module config.     */
  static uint32_t lastI2cMs = 0;
  if (millis() - lastI2cMs < 20) return;   // 50 Hz sampling
  lastI2cMs = millis();
  Wire.beginTransmission(LIDAR_I2C_ADDR);
  Wire.write(0x00);
  if (Wire.endTransmission(false) != 0) return;
  if (Wire.requestFrom((uint8_t)LIDAR_I2C_ADDR, (uint8_t)3) != 3) return;
  uint16_t dist = (uint16_t)Wire.read() | ((uint16_t)Wire.read() << 8);
  Wire.read(); // temperature (unused)
  if (dist == 0 || dist > 4000) return;
  g_distCm  = dist;
  g_strength = 200;          // I2C mode reports no strength — assume OK
  g_frameMs = millis();
  g_framesTotal++;
#else
  while (Serial2.available()) {
    uint8_t b = (uint8_t)Serial2.read();
    if (g_framePos == 0) {
      if (b == 0x59) { g_frame[0] = b; g_framePos = 1; }
    } else if (g_framePos == 1) {
      if (b == 0x59) { g_frame[1] = b; g_framePos = 2; }
      else           { g_framePos = (b == 0x59) ? 1 : 0; }
    } else {
      g_frame[g_framePos++] = b;
      if (g_framePos >= 9) {
        g_framePos = 0;
        lidarChecksumAndParse();
      }
    }
  }
#endif
}

/* =========================================================================
 * Game state mirror (driven ONLY by Node A commands — stray shots ignored)
 * ========================================================================= */
enum HoopState : uint8_t { HB_IDLE, HB_COUNTDOWN, HB_ACTIVE, HB_SD, HB_OVER };

static volatile HoopState g_state   = HB_IDLE;
static uint16_t  g_score        = 0;
static uint32_t  g_lastScoreMs  = 0;
static uint32_t  g_lastCmdMs    = 0;
static uint32_t  g_lastHbMs     = 0;
static uint32_t  g_ledOnMs      = 0;
static uint16_t  g_seqTx        = 0;
static uint16_t  g_cdValue      = 0;

static uint8_t   g_peerMac[6];
static QueueHandle_t g_rxQueue = NULL;

/* =========================================================================
 * ESP-NOW
 * ========================================================================= */
#if defined(HB_ESPNOW_SEND_CB_V2)
static void onDataSent(const wifi_tx_info_t *, esp_now_send_status_t) {}
#else
static void onDataSent(const uint8_t *, esp_now_send_status_t) {}
#endif

#if defined(HB_ESPNOW_RECV_V2)
static void onDataRecv(const esp_now_recv_info_t *, const uint8_t *data, int len) {
#else
static void onDataRecv(const uint8_t *, const uint8_t *data, int len) {
#endif
  if (len != (int)sizeof(struct_message) || !g_rxQueue) return;
  struct_message m;
  memcpy(&m, data, sizeof(m));
  xQueueSend(g_rxQueue, &m, 0);
}

static void sendPacket(struct_message &m) {
  m.seq_id++;
  m.timestamp_ms = millis();
  esp_now_send(g_peerMac, (const uint8_t *)&m, sizeof(m));
}

static void initEspNow() {
  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESPNOW] init FAILED");
    return;
  }
  esp_now_register_send_cb(onDataSent);
  esp_now_register_recv_cb(onDataRecv);

  const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  static const uint8_t cfgMac[6] = MAC_CONTROL_NODE;
  if (macIsPlaceholder(cfgMac)) {
    memcpy(g_peerMac, broadcast, 6);
    Serial.println("[ESPNOW] MAC_CONTROL_NODE not set -> BROADCAST (set it in config.h later)");
  } else {
    memcpy(g_peerMac, cfgMac, 6);
    Serial.println("[ESPNOW] MAC_CONTROL_NODE pinned from config.h");
  }

  esp_now_peer_info_t pi;
  memset(&pi, 0, sizeof(pi));
  memcpy(pi.peer_addr, g_peerMac, 6);
  pi.channel = 0;
  pi.ifidx   = WIFI_IF_STA;
  pi.encrypt = false;
  esp_now_add_peer(&pi);
}

/* =========================================================================
 * Wi-Fi channel scan (Node B never joins the network — it only FINDS the
 * router channel so ESP-NOW matches Node A exactly) + fallback channel
 * ========================================================================= */
enum ScanPhase : uint8_t { SCAN_START, SCAN_WAIT, SCAN_DONE };
static ScanPhase g_scanPhase = SCAN_START;
static uint32_t  g_scanMs    = 0;
static int       g_channel   = 0;

static void lockChannel(int ch, const char *why) {
  g_channel = ch;
  esp_wifi_set_channel((uint8_t)ch, WIFI_SECOND_CHAN_NONE);
  Serial.printf("[CH] ESP-NOW locked to channel %d (%s)\n", ch, why);
  initEspNow();
  g_scanPhase = SCAN_DONE;
  g_state = HB_IDLE;
  g_lastCmdMs = millis();
  seg7ShowDashes();
}

static void scanPoll() {
  if (g_scanPhase == SCAN_START) {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true);
    WiFi.setSleep(false);
    Serial.printf("[WIFI] Node B MAC: %s  <- paste into config.h MAC_HOOP_NODE\n",
                  WiFi.macAddress().c_str());
    Serial.printf("[WIFI] Scanning for '%s' to steal its channel...\n", WIFI_SSID);
    WiFi.scanNetworks(true);          // async — loop() stays free
    g_scanMs = millis();
    g_scanPhase = SCAN_WAIT;
    return;
  }
  if (g_scanPhase == SCAN_WAIT) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
      if (millis() - g_scanMs > 12000UL) {
        WiFi.scanDelete();
        lockChannel(ESP_NOW_CHANNEL, "scan timed out, config fallback");
      }
      return;
    }
    if (n < 0) {  // failed
      lockChannel(ESP_NOW_CHANNEL, "scan failed, config fallback");
      return;
    }
    int bestCh = 0, bestRssi = -9999;
    for (int i = 0; i < n; i++) {
      if (WiFi.SSID(i) == WIFI_SSID && WiFi.RSSI(i) > bestRssi) {
        bestRssi = WiFi.RSSI(i);
        bestCh   = WiFi.channel(i);
      }
    }
    WiFi.scanDelete();
    if (bestCh > 0) {
      Serial.printf("[WIFI] Found '%s' at RSSI %d on channel %d\n",
                    WIFI_SSID, bestRssi, bestCh);
      lockChannel(bestCh, "SSID scan match");
    } else {
      lockChannel(ESP_NOW_CHANNEL, "SSID not found, config fallback");
    }
  }
}

/* =========================================================================
 * Command handling (from Node A)
 * ========================================================================= */
static void applyCommand(const struct_message &m) {
  g_lastCmdMs = millis();

  switch (m.command) {
    case CMD_IDLE:
      g_state = HB_IDLE;
      g_score = 0;
      seg7ShowDashes();
      Serial.println("[CMD] IDLE");
      break;

    case CMD_RESET:
      g_state = HB_IDLE;
      g_score = 0;
      seg7ShowDashes();
      Serial.println("[CMD] RESET");
      break;

    case CMD_STOP_GAME:
      g_state = HB_OVER;
      seg7ShowEnd();
      Serial.printf("[CMD] STOP_GAME (final %u)\n", g_score);
      break;

    case CMD_START_GAME:
    case CMD_SUDDEN_DEATH: {
      bool sd = (m.command == CMD_SUDDEN_DEATH) || (m.flags & FLAG_SD_MODE);
      if (m.flags & FLAG_GAME_ACTIVE) {
        g_state = sd ? HB_SD : HB_ACTIVE;
        seg7ShowNumber(g_score);
        Serial.printf("[CMD] %s LIVE\n", sd ? "SUDDEN_DEATH" : "START_GAME");
      } else {
        g_state = HB_COUNTDOWN;
        g_score = 0;                       // fresh round
        g_cdValue = m.timer_sec;
#if SEG7_SHOW_COUNTDOWN
        seg7ShowNumber((int)m.timer_sec);
#else
        seg7ShowDashes();
#endif
        Serial.printf("[CMD] %s countdown %u\n", sd ? "SUDDEN_DEATH" : "START_GAME",
                      m.timer_sec);
      }
      break;
    }
    default:
      break;
  }
}

/* =========================================================================
 * Basket detection
 * ========================================================================= */
static void registerBasket() {
  g_score++;
  g_lastScoreMs = millis();
  g_ledOnMs     = millis();

  struct_message m;
  memset(&m, 0, sizeof(m));
  m.packet_type   = PKT_SCORE;
  m.score         = g_score;
  m.score_delta   = 1;
  m.lidar_dist_cm = g_distCm;
  m.flags         = FLAG_LIDAR_OK
                  | ((g_state == HB_SD) ? FLAG_SD_MODE | FLAG_GAME_ACTIVE
                                        : FLAG_GAME_ACTIVE);
  sendPacket(m);

  seg7ShowNumber(g_score);
  Serial.printf("[SCORE] Basket #%u  dist=%ucm strength=%u\n",
                g_score, g_distCm, g_strength);
}

static void detectPoll(uint32_t now) {
  if (g_state != HB_ACTIVE && g_state != HB_SD) return;  // stray shots ignored
  if (now - g_lastScoreMs < COOLDOWN_MS) return;         // anti-double-count
  if (!g_distCm || (now - g_frameMs) > LIDAR_FRAME_TIMEOUT) return;
  if (g_distCm < BASKET_DIST_CM && g_strength >= LIDAR_MIN_STRENGTH) {
    registerBasket();
  }
}

/* =========================================================================
 * setup()
 * ========================================================================= */
void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("======================================================");
  Serial.println(" OVERDRIVE : HOOP BLITZ   NODE B  (30-pin hoop)     COM3");
  Serial.println("======================================================");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  seg7Begin();
  seg7ShowDashes();

  // TF-Luna UART
  Serial2.begin(LIDAR_BAUD, SERIAL_8N1, LIDAR_RX_PIN, LIDAR_TX_PIN);
#if defined(LIDAR_USE_I2C)
  Wire.begin(LIDAR_I2C_SDA, LIDAR_I2C_SCL);
  Serial.println("[LIDAR] I2C mode");
#else
  Serial.printf("[LIDAR] UART Serial2 @%u (RX=%d TX=%d)\n",
                (unsigned)LIDAR_BAUD, LIDAR_RX_PIN, LIDAR_TX_PIN);
#endif

  g_rxQueue = xQueueCreate(16, sizeof(struct_message));
  // Wi-Fi channel scan + ESP-NOW init happen in scanPoll() (non-blocking)
  Serial.println("[BOOT] Node B ready. Waiting for Node A commands...");
}

/* =========================================================================
 * loop() — strictly non-blocking
 * ========================================================================= */
void loop() {
  uint32_t now = millis();

  // 1) boot-time channel lock (async scan)
  if (g_scanPhase != SCAN_DONE) { scanPoll(); }

  // 2) LiDAR sampling (continuous, non-blocking)
  lidarPoll();

  // 3) drain ESP-NOW commands from Node A
  struct_message m;
  while (g_rxQueue && xQueueReceive(g_rxQueue, &m, 0) == pdTRUE) {
    if (m.packet_type == PKT_CMD || m.packet_type == PKT_STATE) {
      applyCommand(m);
    }
  }

  // 4) ball detection (ACTIVE / SUDDEN_DEATH only)
  detectPoll(now);

  // 5) if Node A goes quiet mid-game, park safely (never count stray shots)
  if ((g_state == HB_ACTIVE || g_state == HB_SD || g_state == HB_COUNTDOWN) &&
      (now - g_lastCmdMs > CMD_TIMEOUT_MS)) {
    g_state = HB_IDLE;
    g_score = 0;
    seg7ShowDashes();
    Serial.println("[LINK] Node A silent -> IDLE (safety)");
  }

  // 6) heartbeat to Node A (score, sensor health, uptime)
  if (g_scanPhase == SCAN_DONE && now - g_lastHbMs >= HEARTBEAT_MS) {
    g_lastHbMs = now;
    struct_message h;
    memset(&h, 0, sizeof(h));
    h.packet_type   = PKT_HEARTBEAT;
    h.score         = g_score;
    h.lidar_dist_cm = g_distCm;
    h.flags         = ((now - g_frameMs) < LIDAR_FRAME_TIMEOUT ? FLAG_LIDAR_OK : 0)
                    | ((g_state == HB_ACTIVE || g_state == HB_SD) ? FLAG_GAME_ACTIVE : 0)
                    | (g_state == HB_SD ? FLAG_SD_MODE : 0);
    sendPacket(h);
  }

  // 7) segment refresh (only when the value changed)
  if (g_segDirty) {
    g_segDirty = false;
    seg7Flush();
  }

  // 8) onboard LED flash on recent basket (no delay() — timed off-switch)
  digitalWrite(LED_PIN, (now - g_ledOnMs < 80) ? HIGH : LOW);
}
