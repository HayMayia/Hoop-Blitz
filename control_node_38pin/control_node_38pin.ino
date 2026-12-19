/* =========================================================================
 * OVERDRIVE — HOOP BLITZ  |  NODE A: 38-Pin ESP32 Control Node  (COM4)
 * =========================================================================
 * ROLE: Operator counter Game Master.
 *   - Primary TFT display controller (1990s retro-arcade OVERDRIVE theme)
 *   - Operator buttons (INPUT_PULLUP only — NO resistors anywhere)
 *   - Game state machine: IDLE / COUNTDOWN / ACTIVE / SUDDEN_DEATH / GAME_OVER
 *   - ESP-NOW link to Node B (30-pin hoop node) — receives baskets, sends state
 *   - Wi-Fi STA uplink: JSON telemetry via non-blocking FreeRTOS POST queue
 *     (worker pinned to Core 0 => loop() on Core 1 NEVER blocks on the network)
 *   - Session High Score in NVS (Preferences) + hold-to-wipe combo for new shift
 *
 * HARDWARE RULE: no 220 ohm resistors, no discrete LEDs, no new components.
 * ZERO delay() calls in loop() — everything is millis()/FreeRTOS based.
 *
 * Board: 38-pin ESP32 DevKit (CP210x -> COM4), Arduino core 3.x+
 * ========================================================================= */
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdarg.h>

#include "config.h"          // synced copy of ../config.h
#include "shared_protocol.h" // synced copy of ../shared_protocol.h

/* -------------------------------------------------------------------------
 * TFT driver selection (modular — toggled in config.h)
 * ------------------------------------------------------------------------- */
#include <Adafruit_GFX.h>
#if defined(TFT_PANEL_ST7735)
  #include <Adafruit_ST7735.h>
  Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
#else
  #include <Adafruit_ILI9341.h>
  Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);
#endif

/* -------------------------------------------------------------------------
 * OVERDRIVE palette (RGB565)
 * ------------------------------------------------------------------------- */
#define C_BG        0x1082  // deep charcoal
#define C_PANEL     0x18E3  // panel charcoal
#define C_WOOD      0x92A4  // warm wood accent
#define C_GREEN     0x03E7  // evergreen trim
#define C_CYAN      0x07FF  // electric cyan
#define C_ORANGE    0xFD20  // fiery orange
#define C_MAGENTA   0xF81F  // hot magenta
#define C_GOLD      0xFE20  // warm gold
#define C_WHITE     0xFFFF
#define C_GREY      0x8C10
#define C_RED       0xF800

/* -------------------------------------------------------------------------
 * Globals
 * ------------------------------------------------------------------------- */
enum GameState : uint8_t { ST_IDLE, ST_COUNTDOWN, ST_ACTIVE, ST_SD, ST_GAMEOVER };
enum RoundMode : uint8_t { MODE_STANDARD, MODE_SUDDEN_DEATH };

static GameState  g_state       = ST_IDLE;
static RoundMode  g_mode        = MODE_STANDARD;
static uint32_t   g_stateMs     = 0;   // millis() when entered current state
static uint32_t   g_roundStartMs= 0;
static uint32_t   g_roundMs     = ROUND_MS_DEFAULT;
static uint16_t   g_score       = 0;
static uint16_t   g_streak      = 0;
static uint32_t   g_lastBasketMs= 0;
static bool       g_newHigh     = false;
static uint16_t   g_highScore   = 0;
static uint16_t   g_seqTx       = 0;

// link / network diagnostics
static uint32_t   g_bLastMs     = 0;   // last ESP-NOW packet from Node B
static uint32_t   g_bUptimeMs   = 0;
static uint16_t   g_bLidarCm    = 0;
static uint16_t   g_bFlags      = 0;
static uint32_t   g_lastTxMs    = 0;
static uint32_t   g_lastRxMs    = 0;
static uint32_t   g_lastPostOkMs= 0;
static uint32_t   g_lastWifiMs  = 0;
static uint32_t   g_lastHbMs    = 0;
static uint32_t   g_lastStatusMs= 0;
static uint32_t   g_comboFlashMs= 0;
static uint32_t   g_cdStepMs    = 0;
static uint8_t    g_cdShown     = 99;
static uint32_t   g_postFails   = 0;
static uint32_t   g_postDrops   = 0;

static uint8_t    g_peerMac[6];
static bool       g_peerIsBroadcast = true;

static QueueHandle_t g_rxQueue   = NULL;
static QueueHandle_t g_teleQueue = NULL;

// parsed SERVER_URL
static char     g_srvHost[64]  = "";
static char     g_srvPath[96]  = "/api/event";
static uint16_t g_srvPort      = 80;

static Preferences prefs;

/* -------------------------------------------------------------------------
 * Buttons — INPUT_PULLUP, debounced, long-press aware, zero resistors
 * ------------------------------------------------------------------------- */
struct Button {
  uint8_t  pin;
  bool     stable;      // debounced state (true = pressed)
  bool     rawLast;
  uint32_t edgeMs;
  uint32_t downMs;
  bool     longFired;
  bool     pressEvent;  // consumed by game logic each loop
  bool     longEvent;
};
static Button g_btnStart, g_btnReset, g_btnSd;

static void btnInit(Button &b, uint8_t pin) {
  b.pin = pin;
  pinMode(pin, INPUT_PULLUP);
  b.rawLast   = false;
  b.stable    = false;
  b.edgeMs    = 0;
  b.downMs    = 0;
  b.longFired = false;
  b.pressEvent = false;
  b.longEvent  = false;
}

static void btnPoll(Button &b, uint32_t now) {
  // pressEvent  = short click (fires on RELEASE if no long-press happened)
  // longEvent   = fired once when held past LONG_PRESS_MS
  bool raw = (digitalRead(b.pin) == LOW); // active-LOW
  if (raw != b.rawLast) {
    b.rawLast = raw;
    b.edgeMs  = now;
    return;
  }
  if ((now - b.edgeMs) < DEBOUNCE_MS) return;
  if (raw && !b.stable) {            // pressed (debounced)
    b.stable    = true;
    b.downMs    = now;
    b.longFired = false;
  } else if (raw && b.stable) {      // held
    if (!b.longFired && (now - b.downMs) >= LONG_PRESS_MS) {
      b.longFired = true;
      b.longEvent = true;
    }
  } else if (!raw && b.stable) {     // released
    b.stable = false;
    if (!b.longFired) b.pressEvent = true; // short click
  }
}

/* -------------------------------------------------------------------------
 * Tiny TFT helpers — text drawn only when values change (flicker-free)
 * ------------------------------------------------------------------------- */
static int16_t g_W = 320, g_H = 240;

static void txt(int16_t x, int16_t y, uint8_t sz, uint16_t col, const char *s) {
  tft.setTextSize(sz);
  tft.setTextColor(col);
  tft.setCursor(x, y);
  tft.print(s);
}

static void txtC(int16_t cx, int16_t y, uint8_t sz, uint16_t col, const char *s) {
  tft.setTextSize(sz);
  tft.setTextColor(col);
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor(cx - (int16_t)(w / 2) - x1, y);
  tft.print(s);
}

static void fmt2(char *out, uint32_t sec) {
  uint32_t m = sec / 60, s = sec % 60;
  out[0] = '0' + (m / 10); out[1] = '0' + (m % 10);
  out[2] = ':';
  out[3] = '0' + (s / 10); out[4] = '0' + (s % 10);
  out[5] = 0;
}

/* -------------------------------------------------------------------------
 * Screen frames
 * ------------------------------------------------------------------------- */
static void drawHeader(const char *center, uint16_t col) {
  tft.fillRect(0, 0, g_W, g_H / 7, C_GREEN);
  tft.fillRect(0, g_H / 7 - 4, g_W, 4, C_GOLD);
  txtC(g_W / 2, g_H / 22, (g_W >= 240) ? 2 : 1, col, center);
}

static void drawStatusRow() {
  int16_t y = g_H - ((g_W >= 240) ? 20 : 12);
  tft.fillRect(0, y - 2, g_W, g_H - y + 2, C_BG);
  uint8_t sz = (g_W >= 240) ? 1 : 1;
  bool link = (millis() - g_bLastMs) < LINK_TIMEOUT_MS;
  bool wifi = (WiFi.status() == WL_CONNECTED);
  bool srv  = (millis() - g_lastPostOkMs) < 30000UL;

  int16_t x = 4;
  tft.fillRect(x, y + 2, 8, 8, link ? C_CYAN : C_RED);   x += 12;
  txt(x, y, sz, C_GREY, "LINK"); x += 6 * 5 + 8;
  tft.fillRect(x, y + 2, 8, 8, wifi ? C_GREEN : C_RED);  x += 12;
  txt(x, y, sz, C_GREY, "WIFI"); x += 6 * 5 + 8;
  tft.fillRect(x, y + 2, 8, 8, srv ? C_ORANGE : C_RED);  x += 12;
  txt(x, y, sz, C_GREY, "SRV");  x += 6 * 4 + 8;

  char hs[28];
  snprintf(hs, sizeof(hs), "HS:%u", g_highScore);
  txt(g_W - 6 * (int16_t)strlen(hs) - 4, y, sz, C_GOLD, hs);
}

static void drawIdle() {
  tft.fillScreen(C_BG);
  drawHeader("OVERDRIVE", C_GOLD);

  uint8_t tSz  = (g_W >= 240) ? 4 : 2;
  uint8_t sSz  = (g_W >= 240) ? 2 : 1;
  txtC(g_W / 2, g_H / 6, tSz, C_CYAN, "HOOP BLITZ");
  txtC(g_W / 2, g_H / 6 + (tSz * 9) + 6, sSz, C_ORANGE,
       "THE BEST OF THE BEST - GAMES AND FUN");

  // BEAT THE HIGH SCORE board
  int16_t bx = g_W / 8, by = g_H / 2 - 8, bw = g_W - 2 * bx, bh = g_H / 5;
  tft.fillRoundRect(bx, by, bw, bh, 8, C_PANEL);
  tft.drawRoundRect(bx, by, bw, bh, 8, C_GOLD);
  txtC(g_W / 2, by + 8, sSz, C_MAGENTA, "BEAT THE HIGH SCORE");
  char v[12]; snprintf(v, sizeof(v), "%u", g_highScore);
  txtC(g_W / 2, by + bh / 3 + 4, (g_W >= 240) ? 5 : 3, C_GOLD, v);

  // round selector
  char rs[40];
  snprintf(rs, sizeof(rs), "ROUND: %lus  (hold START to toggle)",
           (unsigned long)(g_roundMs / 1000UL));
  txtC(g_W / 2, by + bh + 12, sSz, C_WHITE, rs);
  txtC(g_W / 2, by + bh + 12 + (sSz * 10) + 4, sSz, C_GREY,
       "START=play  SD=1-shot  RESET=abort");
  txtC(g_W / 2, by + bh + 12 + 2 * ((sSz * 10) + 4), sSz, C_WOOD,
       "HOLD START+RESET 3s: WIPE HIGH SCORE");

  drawStatusRow();
}

static void drawCountdown(int n) {
  tft.fillScreen(C_BG);
  drawHeader("GET READY", C_ORANGE);
  char d[2] = { (char)('0' + n), 0 };
  txtC(g_W / 2, g_H / 3, (g_W >= 240) ? 8 : 5, C_CYAN, d);
  if (g_mode == MODE_SUDDEN_DEATH)
    txtC(g_W / 2, g_H / 3 + (g_W >= 240 ? 80 : 44), (g_W >= 240) ? 2 : 1,
         C_MAGENTA, "SUDDEN DEATH - ONE SHOT");
  drawStatusRow();
}

static void drawGameFrame() {
  tft.fillScreen(C_BG);
  drawHeader(g_mode == MODE_SUDDEN_DEATH ? "SUDDEN DEATH" : "HOOP BLITZ",
             g_mode == MODE_SUDDEN_DEATH ? C_MAGENTA : C_GREEN);

  // score block (left)
  int16_t sx = g_W / 12;
  txt(sx, g_H / 5, (g_W >= 240) ? 2 : 1, C_ORANGE, "SCORE");
  char sc[8]; snprintf(sc, sizeof(sc), "%u", g_score);
  txt(sx, g_H / 5 + (g_W >= 240 ? 26 : 14), (g_W >= 240) ? 7 : 4, C_CYAN, sc);

  // timer block (right)
  int16_t tx = (g_W * 5) / 8;
  txt(tx, g_H / 5, (g_W >= 240) ? 2 : 1, C_ORANGE,
      g_mode == MODE_SUDDEN_DEATH ? "WINDOW" : "TIME");
  char tm[8]; fmt2(tm, 0);
  txt(tx, g_H / 5 + (g_W >= 240 ? 26 : 14), (g_W >= 240) ? 5 : 3, C_GOLD, tm);

  if (g_mode == MODE_SUDDEN_DEATH)
    txtC(g_W / 2, (g_H * 3) / 4, (g_W >= 240) ? 2 : 1, C_MAGENTA,
         "ONE SHOT WINS THE TIE!");
  drawStatusRow();
}

static void drawGameOver() {
  tft.fillScreen(C_BG);
  drawHeader("GAME OVER", C_ORANGE);
  uint8_t tSz = (g_W >= 240) ? 3 : 2;
  txtC(g_W / 2, g_H / 4, tSz, C_WHITE, "FINAL SCORE");
  char sc[8]; snprintf(sc, sizeof(sc), "%u", g_score);
  txtC(g_W / 2, g_H / 4 + (tSz * 10) + 8, (g_W >= 240) ? 8 : 5,
       g_newHigh ? C_GOLD : C_CYAN, sc);

  if (g_newHigh) {
    txtC(g_W / 2, (g_H * 2) / 3, (g_W >= 240) ? 3 : 2, C_GOLD, "NEW HIGH SCORE!");
  } else {
    char msg[40];
    if (g_score == 0 && g_mode == MODE_SUDDEN_DEATH)
      snprintf(msg, sizeof(msg), "MISSED! TIE STILL STANDS");
    else
      snprintf(msg, sizeof(msg), "BEAT %u TO OWN THE BOARD", g_highScore);
    txtC(g_W / 2, (g_H * 2) / 3, (g_W >= 240) ? 2 : 1, C_MAGENTA, msg);
  }
  txtC(g_W / 2, (g_H * 5) / 6, (g_W >= 240) ? 1 : 1, C_GREY,
       "RESET=menu  or wait for auto-return");
  drawStatusRow();
}

/* -------------------------------------------------------------------------
 * Telemetry: FreeRTOS queue + Core-0 HTTP worker (loop() NEVER blocks)
 * ------------------------------------------------------------------------- */
struct TeleEvent { char json[320]; };

static void parseServerUrl() {
  const char *u = SERVER_URL;
  if (strncmp(u, "http://", 7) == 0) u += 7;
  const char *slash = strchr(u, '/');
  const char *colon = strchr(u, ':');
  size_t hostLen;
  if (colon && (!slash || colon < slash)) {
    hostLen = (size_t)(colon - u);
    g_srvPort = (uint16_t)atoi(colon + 1);
  } else if (slash) {
    hostLen = (size_t)(slash - u);
    g_srvPort = 80;
  } else {
    hostLen = strlen(u);
    g_srvPort = 80;
  }
  if (hostLen >= sizeof(g_srvHost)) hostLen = sizeof(g_srvHost) - 1;
  memcpy(g_srvHost, u, hostLen);
  g_srvHost[hostLen] = 0;
  if (slash) {
    strncpy(g_srvPath, slash, sizeof(g_srvPath) - 1);
    g_srvPath[sizeof(g_srvPath) - 1] = 0;
  }
  Serial.printf("[NET] Telemetry target: %s:%u%s\n", g_srvHost, g_srvPort, g_srvPath);
}

static void enqueuef(const char *fmt, ...) {
  if (!g_teleQueue) return;
  TeleEvent ev;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(ev.json, sizeof(ev.json), fmt, ap);
  va_end(ap);
  if (xQueueSend(g_teleQueue, &ev, 0) != pdTRUE) g_postDrops++;
}

static bool httpPostJson(const char *body) {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClient client;
  client.setTimeout(2000);
  if (!client.connect(g_srvHost, g_srvPort)) {
    g_postFails++;
    return false;
  }
  size_t len = strlen(body);
  client.printf("POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\n"
                "Connection: close\r\nContent-Length: %u\r\n\r\n",
                g_srvPath, g_srvHost, (unsigned)len);
  client.print(body);
  uint32_t t0 = millis();
  while (client.connected() && (millis() - t0) < 1500UL) {
    if (client.available()) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  bool ok = false;
  if (client.available()) {
    String status = client.readStringUntil('\n');
    ok = status.indexOf("200") >= 0 || status.indexOf("204") >= 0;
  }
  client.stop();
  if (ok) { g_lastPostOkMs = millis(); }
  else    { g_postFails++; }
  return ok;
}

static void telemetryTask(void *) {
  TeleEvent ev;
  for (;;) {
    if (xQueueReceive(g_teleQueue, &ev, pdMS_TO_TICKS(250)) == pdTRUE) {
      httpPostJson(ev.json);
    }
  }
}

/* -------------------------------------------------------------------------
 * ESP-NOW
 * ------------------------------------------------------------------------- */
static void sendPacket(struct_message &m) {
  m.seq_id++;
  m.timestamp_ms = millis();
  esp_now_send(g_peerMac, (const uint8_t *)&m, sizeof(m));
  g_lastTxMs = millis();
}

static void sendCmd(uint8_t cmd, uint16_t timerSec, uint16_t flags) {
  struct_message m;
  memset(&m, 0, sizeof(m));
  m.packet_type = (cmd == CMD_NONE) ? PKT_STATE : PKT_CMD;
  m.command     = cmd;
  m.score       = g_score;
  m.timer_sec   = timerSec;
  m.flags       = flags | (WiFi.status() == WL_CONNECTED ? FLAG_WIFI_OK : 0)
                        | ((millis() - g_bLastMs) < LINK_TIMEOUT_MS ? FLAG_B_ONLINE : 0);
  sendPacket(m);
}

static uint16_t currentStateFlags() {
  uint16_t f = 0;
  if (g_state == ST_ACTIVE || g_state == ST_SD) f |= FLAG_GAME_ACTIVE;
  if (g_mode == MODE_SUDDEN_DEATH)             f |= FLAG_SD_MODE;
  return f;
}

#if defined(HB_ESPNOW_SEND_CB_V2)
static void onDataSent(const wifi_tx_info_t *, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS) { /* retried next heartbeat */ }
}
#else
static void onDataSent(const uint8_t *, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS) { /* retried next heartbeat */ }
}
#endif

#if defined(HB_ESPNOW_RECV_V2)
static void onDataRecv(const esp_now_recv_info_t *, const uint8_t *data, int len) {
#else
static void onDataRecv(const uint8_t *, const uint8_t *data, int len) {
#endif
  if (len != (int)sizeof(struct_message) || !g_rxQueue) return;
  struct_message m;
  memcpy(&m, data, sizeof(m));
  xQueueSend(g_rxQueue, &m, 0);   // fast copy out of Wi-Fi task context
}

static void initEspNow() {
  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESPNOW] init FAILED");
    return;
  }
  esp_now_register_send_cb(onDataSent);
  esp_now_register_recv_cb(onDataRecv);

  const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  static const uint8_t cfgMac[6] = MAC_HOOP_NODE;
  if (macIsPlaceholder(cfgMac)) {
    memcpy(g_peerMac, broadcast, 6);
    g_peerIsBroadcast = true;
    Serial.println("[ESPNOW] MAC_HOOP_NODE not set -> using BROADCAST (set it in config.h later)");
  } else {
    memcpy(g_peerMac, cfgMac, 6);
    g_peerIsBroadcast = false;
    Serial.println("[ESPNOW] MAC_HOOP_NODE pinned from config.h");
  }

  esp_now_peer_info_t pi;
  memset(&pi, 0, sizeof(pi));
  memcpy(pi.peer_addr, g_peerMac, 6);
  pi.channel = 0;              // 0 = follow the current (STA) channel
  pi.ifidx   = WIFI_IF_STA;
  pi.encrypt = false;
  if (esp_now_add_peer(&pi) != ESP_OK)
    Serial.println("[ESPNOW] add_peer reported an issue (may already exist)");

  Serial.printf("[ESPNOW] up on channel %d\n", WiFi.channel());
}

/* -------------------------------------------------------------------------
 * Inbound packet handling (from Node B)
 * ------------------------------------------------------------------------- */
static void endGame(bool fromBasket);   // forward decl (defined in Game flow)

static void handlePacket(const struct_message &m) {
  g_lastRxMs = millis();

  if (m.packet_type == PKT_SCORE) {
    g_bLastMs    = millis();
    g_bLidarCm   = m.lidar_dist_cm;
    g_bFlags     = m.flags;
    g_score      = m.score;          // Node B owns the basket counter (absolute)
    g_bUptimeMs  = m.timestamp_ms;

    uint32_t now = millis();
    if (g_streak > 0 && (now - g_lastBasketMs) < COMBO_WINDOW_MS) g_streak++;
    else g_streak = 1;
    g_lastBasketMs = now;
    g_comboFlashMs = now + 700;

    Serial.printf("[GAME] Basket! score=%u streak=%u dist=%ucm\n",
                  g_score, g_streak, m.lidar_dist_cm);
    enqueuef("{\"type\":\"score\",\"score\":%u,\"streak\":%u,\"dist_cm\":%u,\"ts\":%lu}",
             g_score, g_streak, m.lidar_dist_cm, (unsigned long)now);

    if (g_state == ST_SD && g_score > 0) {
      endGame(true);                 // 1-shot: first basket wins the tie
    }
  } else if (m.packet_type == PKT_HEARTBEAT) {
    g_bLastMs    = millis();
    g_bUptimeMs  = m.timestamp_ms;
    g_bLidarCm   = m.lidar_dist_cm;
    g_bFlags     = m.flags;
    if (m.score > 0 && g_state == ST_ACTIVE && m.score != g_score) {
      g_score = m.score;             // heal missed score packets
    }
  }
}

/* -------------------------------------------------------------------------
 * Game flow
 * ------------------------------------------------------------------------- */
static void startCountdown(RoundMode mode) {
  g_mode        = mode;
  g_score       = 0;
  g_streak      = 0;
  g_newHigh     = false;
  g_state       = ST_COUNTDOWN;
  g_stateMs     = millis();
  g_cdStepMs    = 0;
  g_cdShown     = 99;
  Serial.printf("[GAME] Countdown -> %s\n",
                mode == MODE_SUDDEN_DEATH ? "SUDDEN_DEATH" : "STANDARD");
  enqueuef("{\"type\":\"game_start\",\"mode\":\"%s\",\"round_ms\":%lu,\"ts\":%lu}",
           mode == MODE_SUDDEN_DEATH ? "sudden_death" : "standard",
           (unsigned long)(mode == MODE_SUDDEN_DEATH ? SD_WINDOW_MS : g_roundMs),
           (unsigned long)millis());
  sendCmd(mode == MODE_SUDDEN_DEATH ? CMD_SUDDEN_DEATH : CMD_START_GAME,
          3, 0); // countdown "3", shots still ignored on Node B
}

static void beginPlay() {
  g_state        = (g_mode == MODE_SUDDEN_DEATH) ? ST_SD : ST_ACTIVE;
  g_stateMs      = millis();
  g_roundStartMs = millis();
  drawGameFrame();
  sendCmd(g_mode == MODE_SUDDEN_DEATH ? CMD_SUDDEN_DEATH : CMD_START_GAME,
          0, currentStateFlags());   // FLAG_GAME_ACTIVE -> Node B arms the sensor
  Serial.println("[GAME] LIVE");
}

static void endGame(bool fromBasket) {
  uint32_t dur = millis() - g_roundStartMs;
  g_newHigh = (g_score > g_highScore);
  if (g_newHigh) {
    g_highScore = g_score;
    prefs.putUShort("hs", g_highScore);
    Serial.printf("[GAME] NEW HIGH SCORE: %u\n", g_highScore);
  }
  g_state   = ST_GAMEOVER;
  g_stateMs = millis();
  drawGameOver();
  sendCmd(CMD_STOP_GAME, 0, g_newHigh ? FLAG_NEW_HIGH : 0);
  enqueuef("{\"type\":\"game_over\",\"final_score\":%u,\"duration_ms\":%lu,\"mode\":\"%s\","
           "\"new_high\":%s,\"ts\":%lu}",
           g_score, (unsigned long)dur,
           g_mode == MODE_SUDDEN_DEATH ? "sudden_death" : "standard",
           g_newHigh ? "true" : "false", (unsigned long)millis());
  (void)fromBasket;
}

static void toIdle() {
  g_state   = ST_IDLE;
  g_stateMs = millis();
  drawIdle();
  sendCmd(CMD_IDLE, 0, 0);
}

static void wipeHighScore() {
  g_highScore = 0;
  prefs.putUShort("hs", 0);
  enqueuef("{\"type\":\"high_score_wipe\",\"ts\":%lu}", (unsigned long)millis());
  Serial.println("[GAME] High score WIPED (new shift)");
  tft.fillScreen(C_BG);
  txtC(g_W / 2, g_H / 2 - 10, (g_W >= 240) ? 3 : 2, C_MAGENTA, "HIGH SCORE WIPED!");
  txtC(g_W / 2, g_H / 2 + 30, (g_W >= 240) ? 2 : 1, C_GOLD, "Fresh board for the new shift");
  g_stateMs = millis();
  drawIdle();
}

/* -------------------------------------------------------------------------
 * Wi-Fi maintenance (background, never blocks an active game)
 * ------------------------------------------------------------------------- */
static void wifiMaintain(uint32_t now) {
  static bool warned = false;
  if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
    if (!warned) {
      warned = true;
      Serial.println("[NET] WIFI_SSID not set in config.h - running ESP-NOW only");
    }
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    if (now - g_lastWifiMs > WIFI_RETRY_MS) {
      g_lastWifiMs = now;
      Serial.println("[NET] Wi-Fi down - background reconnect...");
      WiFi.reconnect();
    }
  }
}

/* -------------------------------------------------------------------------
 * setup()
 * ------------------------------------------------------------------------- */
void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("======================================================");
  Serial.println(" OVERDRIVE : HOOP BLITZ   NODE A  (38-pin control)  COM4");
  Serial.println("======================================================");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Wi-Fi STA (also fetches our MAC for pairing)
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.printf("[WIFI] Node A MAC: %s  <- paste into config.h MAC_CONTROL_NODE\n",
                WiFi.macAddress().c_str());

  // lock an initial ESP-NOW channel (rides the AP channel once associated)
  esp_wifi_set_channel(ESP_NOW_CHANNEL, WIFI_SECOND_CHAN_NONE);

  if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") != 0) {
    Serial.printf("[WIFI] Connecting to %s ...\n", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }

  btnInit(g_btnStart, BTN_START_PIN);
  btnInit(g_btnReset, BTN_RESET_PIN);
  btnInit(g_btnSd,    BTN_SD_PIN);

  // TFT
#if defined(TFT_PANEL_ST7735)
  tft.initR(INITR_BLACKTAB);
#else
  tft.begin();
#endif
  if (TFT_BL >= 0) { pinMode(TFT_BL, OUTPUT); digitalWrite(TFT_BL, HIGH); }
  tft.setRotation(TFT_ROTATION);
  g_W = tft.width();
  g_H = tft.height();

  // High score from NVS
  prefs.begin("hoopblitz", false);
  g_highScore = prefs.getUShort("hs", 0);
  Serial.printf("[GAME] Session High Score loaded: %u\n", g_highScore);

  // queues + telemetry worker on Core 0 (loop() stays free on Core 1)
  g_rxQueue   = xQueueCreate(16, sizeof(struct_message));
  g_teleQueue = xQueueCreate(24, sizeof(TeleEvent));
  parseServerUrl();
  xTaskCreatePinnedToCore(telemetryTask, "hbTele", 8192, NULL, 1, NULL, 0);

  initEspNow();
  drawIdle();

  Serial.println("[BOOT] Node A ready. Buttons: START=32 RESET=33 SD=25 (INPUT_PULLUP)");
}

/* -------------------------------------------------------------------------
 * loop() — Core 1, strictly non-blocking
 * ------------------------------------------------------------------------- */
void loop() {
  uint32_t now = millis();

  // ---- buttons ----------------------------------------------------------
  btnPoll(g_btnStart, now);
  btnPoll(g_btnReset, now);
  btnPoll(g_btnSd,    now);

  // ---- high-score wipe combo (IDLE only, latched until release) ----------
  {
    static bool wipeLatched = false;
    if (!(g_btnStart.stable && g_btnReset.stable)) wipeLatched = false;
    if (g_state == ST_IDLE && g_btnStart.stable && g_btnReset.stable && !wipeLatched &&
        (now - max(g_btnStart.downMs, g_btnReset.downMs)) >= WIPE_HOLD_MS) {
      wipeLatched = true;
      wipeHighScore();
      g_btnStart.longFired = g_btnReset.longFired = true; // swallow repeats
      g_btnStart.pressEvent = g_btnReset.pressEvent = false;
    }
  }

  // ---- button semantics per state --------------------------------------
  if (g_btnReset.pressEvent) {
    if (g_state == ST_GAMEOVER || g_state == ST_ACTIVE || g_state == ST_SD ||
        g_state == ST_COUNTDOWN) {
      toIdle();
    }
  }
  if (g_state == ST_IDLE) {
    if (g_btnStart.longEvent && !g_btnReset.stable) {   // not part of wipe combo
      g_roundMs = (g_roundMs == ROUND_MS_DEFAULT) ? ROUND_MS_ALT : ROUND_MS_DEFAULT;
      Serial.printf("[GAME] Round length now %lus\n", (unsigned long)(g_roundMs / 1000));
      enqueuef("{\"type\":\"mode_change\",\"round_ms\":%lu,\"ts\":%lu}",
               (unsigned long)g_roundMs, (unsigned long)now);
      drawIdle();
    } else if (g_btnStart.pressEvent) {
      startCountdown(MODE_STANDARD);
    }
    if (g_btnSd.pressEvent) {
      startCountdown(MODE_SUDDEN_DEATH);
    }
  }

  // ---- state machine ----------------------------------------------------
  switch (g_state) {
    case ST_COUNTDOWN: {
      uint32_t el = now - g_stateMs;
      uint8_t  step = (uint8_t)(el / COUNTDOWN_STEP_MS); // 0,1,2 => 3,2,1
      if (step < 3) {
        uint8_t n = 3 - step;
        if (n != g_cdShown) {
          g_cdShown = n;
          drawCountdown(n);
          sendCmd(g_mode == MODE_SUDDEN_DEATH ? CMD_SUDDEN_DEATH : CMD_START_GAME,
                  n, g_mode == MODE_SUDDEN_DEATH ? FLAG_SD_MODE : 0);
        }
      } else {
        beginPlay();
      }
      break;
    }
    case ST_ACTIVE: {
      uint32_t el = now - g_roundStartMs;
      if (el >= g_roundMs) { endGame(false); break; }
      uint32_t left = (g_roundMs - el + 999) / 1000;
      static uint32_t lastLeft = 99999;
      if (left != lastLeft) {
        lastLeft = left;
        char tm[8]; fmt2(tm, left);
        int16_t tx = (g_W * 5) / 8;
        tft.fillRect(tx, g_H / 5 + (g_W >= 240 ? 26 : 14), g_W / 3, (g_W >= 240 ? 44 : 28), C_BG);
        txt(tx, g_H / 5 + (g_W >= 240 ? 26 : 14), (g_W >= 240) ? 5 : 3, C_GOLD, tm);
      }
      break;
    }
    case ST_SD: {
      uint32_t el = now - g_roundStartMs;
      if (el >= SD_WINDOW_MS) { endGame(false); break; }
      uint32_t left = (SD_WINDOW_MS - el + 999) / 1000;
      static uint32_t lastLeftSd = 99999;
      if (left != lastLeftSd) {
        lastLeftSd = left;
        char tm[8]; fmt2(tm, left);
        int16_t tx = (g_W * 5) / 8;
        tft.fillRect(tx, g_H / 5 + (g_W >= 240 ? 26 : 14), g_W / 3, (g_W >= 240 ? 44 : 28), C_BG);
        txt(tx, g_H / 5 + (g_W >= 240 ? 26 : 14), (g_W >= 240) ? 5 : 3, C_GOLD, tm);
      }
      break;
    }
    case ST_GAMEOVER: {
      // flash NEW HIGH SCORE banner
      if (g_newHigh && (now - g_stateMs) < GAMEOVER_HOLD_MS) {
        uint8_t phase = ((now - g_stateMs) / 400) & 1;
        txtC(g_W / 2, (g_H * 2) / 3, (g_W >= 240) ? 3 : 2,
             phase ? C_GOLD : C_MAGENTA, "NEW HIGH SCORE!");
      }
      if (now - g_stateMs >= GAMEOVER_HOLD_MS) toIdle();
      break;
    }
    default: break;
  }

  // ---- live score / combo redraws (only on change) ----------------------
  static uint16_t drawnScore = 0xFFFF;
  if (g_state == ST_ACTIVE || g_state == ST_SD) {
    if (g_score != drawnScore) {
      drawnScore = g_score;
      char sc[8]; snprintf(sc, sizeof(sc), "%u", g_score);
      int16_t sx = g_W / 12;
      tft.fillRect(sx, g_H / 5 + (g_W >= 240 ? 26 : 14), g_W / 2, (g_W >= 240 ? 60 : 34), C_BG);
      txt(sx, g_H / 5 + (g_W >= 240 ? 26 : 14), (g_W >= 240) ? 7 : 4, C_CYAN, sc);
    }
    // streak/combo flash strip
    static bool comboDrawn = false;
    if (now < g_comboFlashMs && g_streak >= 2) {
      if (!comboDrawn) {
        comboDrawn = true;
        char cb[20]; snprintf(cb, sizeof(cb), "COMBO x%u!", g_streak);
        txtC(g_W / 2, (g_H * 3) / 4 + 16, (g_W >= 240) ? 2 : 1, C_MAGENTA, cb);
      }
    } else if (comboDrawn) {
      comboDrawn = false;
      tft.fillRect(0, (g_H * 3) / 4 + 12, g_W, (g_W >= 240 ? 22 : 14), C_BG);
      if (g_mode == MODE_SUDDEN_DEATH)
        txtC(g_W / 2, (g_H * 3) / 4, (g_W >= 240) ? 2 : 1, C_MAGENTA,
             "ONE SHOT WINS THE TIE!");
    }
    if (g_score != drawnScore) { /* drawn above */ }
  } else {
    drawnScore = 0xFFFF;
  }

  // ---- drain ESP-NOW rx queue ------------------------------------------
  struct_message m;
  while (g_rxQueue && xQueueReceive(g_rxQueue, &m, 0) == pdTRUE) {
    handlePacket(m);
  }

  // ---- heartbeats: ESP-NOW state re-sync + telemetry --------------------
  if (now - g_lastHbMs >= HEARTBEAT_MS) {
    g_lastHbMs = now;

    // re-send current state so a lost command self-heals
    if (g_state == ST_ACTIVE || g_state == ST_SD) {
      sendCmd(g_mode == MODE_SUDDEN_DEATH ? CMD_SUDDEN_DEATH : CMD_START_GAME,
              0, currentStateFlags());
    }

    bool link = (now - g_bLastMs) < LINK_TIMEOUT_MS;
    uint32_t timerSec = 0;
    if (g_state == ST_ACTIVE) {
      uint32_t el = now - g_roundStartMs;
      timerSec = (el < g_roundMs) ? (g_roundMs - el + 999) / 1000 : 0;
    } else if (g_state == ST_SD) {
      uint32_t el = now - g_roundStartMs;
      timerSec = (el < SD_WINDOW_MS) ? (SD_WINDOW_MS - el + 999) / 1000 : 0;
    } else if (g_state == ST_COUNTDOWN) {
      uint32_t el = now - g_stateMs;
      timerSec = (el < 3000) ? (3 - el / 1000) : 0;
    }
    enqueuef("{\"type\":\"heartbeat\",\"uptime_ms\":%lu,\"wifi_rssi\":%d,"
             "\"high_score\":%u,\"score\":%u,\"state\":\"%s\",\"timer_sec\":%lu,"
             "\"node_b_online\":%s,\"node_b_uptime_ms\":%lu,\"node_b_lidar_cm\":%u,"
             "\"post_fails\":%lu,\"post_drops\":%lu,\"seq\":%u,\"ts\":%lu}",
             (unsigned long)now,
             (WiFi.status() == WL_CONNECTED) ? (int)WiFi.RSSI() : 0,
             g_highScore, g_score,
             g_state == ST_IDLE ? "IDLE" :
             g_state == ST_COUNTDOWN ? "COUNTDOWN" :
             g_state == ST_ACTIVE ? "ACTIVE" :
             g_state == ST_SD ? "SUDDEN_DEATH" : "GAME_OVER",
             (unsigned long)timerSec,
             link ? "true" : "false",
             (unsigned long)g_bUptimeMs, g_bLidarCm,
             (unsigned long)g_postFails, (unsigned long)g_postDrops,
             g_seqTx, (unsigned long)now);

    if (WiFi.status() == WL_CONNECTED)
      Serial.printf("[NET] rssi=%d channel=%d | [LINK] node B %s\n",
                    (int)WiFi.RSSI(), WiFi.channel(), link ? "ONLINE" : "offline");
  }

  // ---- status row redraw (only on change) ------------------------------
  if (now - g_lastStatusMs >= 500) {
    g_lastStatusMs = now;
    static uint32_t lastSig = 0xFFFFFFFF;
    uint32_t sig = ((now - g_bLastMs) < LINK_TIMEOUT_MS ? 1 : 0)
                 | ((WiFi.status() == WL_CONNECTED) ? 2 : 0)
                 | ((now - g_lastPostOkMs) < 30000UL ? 4 : 0)
                 | ((uint32_t)g_highScore << 3);
    if (sig != lastSig) {
      lastSig = sig;
      drawStatusRow();
    }
  }

  // ---- Wi-Fi background reconnect --------------------------------------
  wifiMaintain(now);

  // ---- diagnostic LED: blinks on TX/RX activity -------------------------
  digitalWrite(LED_PIN, ((now - g_lastTxMs < 90) || (now - g_lastRxMs < 90)) ? HIGH : LOW);

  // consume one-shot button events
  g_btnStart.pressEvent = g_btnStart.longEvent = false;
  g_btnReset.pressEvent = g_btnReset.longEvent = false;
  g_btnSd.pressEvent    = g_btnSd.longEvent    = false;
}
