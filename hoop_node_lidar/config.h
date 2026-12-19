/* =========================================================================
 * OVERDRIVE — HOOP BLITZ  |  config.h  (SINGLE SOURCE OF TRUTH)
 * =========================================================================
 * Edit the repo-root copy ONLY. UPLOAD_OVERDRIVE.bat auto-syncs this file
 * into both sketch folders before every compile/upload (the sketch-folder
 * copies are byte-identical to this master).
 *
 * STALL: "OVERDRIVE: THE BEST OF THE BEST - FOOD, GAMES AND A WHOLE LOT OF FUN"
 * HARD RULE: NO 220 ohm resistors, NO discrete LEDs, NO new components.
 *            INPUT_PULLUP buttons + module-integrated parts ONLY.
 * ========================================================================= */
#pragma once

/* ========================================================================
 * 1. WI-FI + HOME SERVER  (Node A uplink)
 * ====================================================================== */
#define WIFI_SSID       "YOUR_WIFI_SSID"        // <-- your home router SSID
#define WIFI_PASSWORD   "YOUR_WIFI_PASSWORD"    // <-- your home router password

// Node A POSTs JSON telemetry here. MUST be the home PC's LAN IP as seen by
// the ESP32 (NOT 127.0.0.1). Default port 8080 (see server_dashboard/server.js).
#define SERVER_URL      "http://192.168.1.50:8080/api/event"

/* ========================================================================
 * 2. ESP-NOW PEERING + CHANNEL
 * ====================================================================== */
// Read each board's MAC from the Serial Monitor at 115200 (printed on boot),
// then paste them here. Leave as all-0x00 to auto-use ESP-NOW broadcast
// (works immediately after first flash; enter MACs later for rock-solid links).
#define MAC_CONTROL_NODE  {0x00,0x00,0x00,0x00,0x00,0x00}  // Node A (38-pin, COM4)
#define MAC_HOOP_NODE     {0x00,0x00,0x00,0x00,0x00,0x00}  // Node B (30-pin, COM3)

// Fallback Wi-Fi/ESP-NOW channel (1..13). Node A normally locks to the router
// channel; Node B scans for WIFI_SSID and follows. This is used when the SSID
// is not found (e.g. no router at the fair) - both boards must agree on it.
#define ESP_NOW_CHANNEL   6

/* ========================================================================
 * 3. GAMEPLAY TIMING
 * ====================================================================== */
#define ROUND_MS_DEFAULT    30000UL   // standard round = 30 s
#define ROUND_MS_ALT        60000UL   // long-press START in IDLE toggles to 60 s
#define COUNTDOWN_STEP_MS   1000UL    // 3-2-1 cadence
#define SD_WINDOW_MS        20000UL   // SUDDEN_DEATH: one shot within this window
#define GAMEOVER_HOLD_MS    8000UL    // GAME_OVER auto-returns to IDLE after this
#define COMBO_WINDOW_MS     2500UL    // two baskets within this window = COMBO flash
#define WIPE_HOLD_MS        3000UL    // hold START+RESET in IDLE to wipe High Score
#define LONG_PRESS_MS       800UL     // button long-press threshold
#define DEBOUNCE_MS         30UL      // button debounce

/* ========================================================================
 * 4. SENSING / LINK TUNING
 * ====================================================================== */
#define COOLDOWN_MS         650UL    // anti-double-count (rim rattle / net sway / hands)
#define BASKET_DIST_CM      60       // ball counts when LiDAR sees closer than this
#define LIDAR_MIN_STRENGTH  20       // reject weak/sun-noise returns below this
#define LIDAR_FRAME_TIMEOUT 500UL    // no frame for this long = "LiDAR suspect"
#define HEARTBEAT_MS        2000UL   // ESP-NOW + telemetry heartbeat period
#define LINK_TIMEOUT_MS     5000UL   // A: Node B "offline" after this silence
#define CMD_TIMEOUT_MS      10000UL  // B: fall back to IDLE if Node A goes quiet
#define WIFI_RETRY_MS       5000UL   // background Wi-Fi reconnect cadence

/* ========================================================================
 * 5. NODE A — 38-PIN ESP32 (COM4) PINS
 *    Buttons: INPUT_PULLUP, active-LOW, no resistors.
 * ====================================================================== */
#define BTN_START_PIN   32   // START / MODE (short=start, long=toggle 30s/60s)
#define BTN_RESET_PIN   33   // RESET / abort / back to IDLE
#define BTN_SD_PIN      25   // SUDDEN_DEATH 1-shot tiebreaker start
#define LED_PIN         2    // onboard LED: link/TX/RX diagnostics (both boards)

// --- SPI TFT display (modular: change driver + pins here only) -------------
// Select EXACTLY ONE panel:
#define TFT_PANEL_ILI9341          // 2.8" 320x240 (Adafruit_ILI9341)  <-- default
// #define TFT_PANEL_ST7735       // 1.8" 128x160 (Adafruit_ST7735)

#define TFT_CS    13   // any free GPIO is fine for CS (13 keeps strapping pins clean)
#define TFT_DC    16
#define TFT_RST   17   // tie to the module RST pin
#define TFT_BL    4    // backlight (module pin); driven HIGH. Set to -1 if unused.
// VSPI defaults used by Adafruit drivers on ESP32: SCK=18, MISO=19, MOSI=23
#define TFT_SCK   18
#define TFT_MOSI  23
#define TFT_MISO  19
#define TFT_ROTATION 1 // 1 = landscape

/* ========================================================================
 * 6. NODE B — 30-PIN ESP32 (COM3) PINS
 * ====================================================================== */
// --- TF-Luna LiDAR (UART mode, default) ----------------------------------
#define LIDAR_RX_PIN    16   // ESP32 RX2  <- TF-Luna TX (yellow)
#define LIDAR_TX_PIN    17   // ESP32 TX2  -> TF-Luna RX (white)
#define LIDAR_BAUD      115200
// --- TF-Luna I2C option (commented alternative; solder-free 4-wire): ------
// #define LIDAR_USE_I2C
// #define LIDAR_I2C_SDA  21
// #define LIDAR_I2C_SCL  22
// #define LIDAR_I2C_ADDR 0x10

// --- 7-segment module (select EXACTLY ONE; both drivers built-in) --------
#define SEG7_TM1637                 // 4-digit TM1637 module (on-board resistors) <-- default
// #define SEG7_MAX7219            // MAX7219 8-digit module
#if defined(SEG7_TM1637)
  #define SEG7_CLK_PIN  26
  #define SEG7_DIO_PIN  27
#elif defined(SEG7_MAX7219)
  #define MAX7219_DIN   23
  #define MAX7219_CLK   18
  #define MAX7219_CS    5
#endif
#define SEG7_BRIGHTNESS 7          // 0..7
#define SEG7_SHOW_COUNTDOWN 1      // 1 = show 3-2-1 during COUNTDOWN; 0 = show "---"

/* ========================================================================
 * 7. ESP-NOW SEND-CALLBACK SIGNATURE OVERRIDE (rarely needed)
 *    Core 3.x normally:  void cb(const uint8_t *mac_addr, esp_now_send_status_t st)
 *    Some newer 3.x cores (IDF 5.4+):  void cb(const wifi_tx_info_t *tx_info, ...)
 *    If the compiler errors on onDataSent's FIRST parameter, comment/uncomment:
 * ====================================================================== */
// #define HB_ESPNOW_SEND_CB_V1   // force (const uint8_t *mac_addr, status)
// #define HB_ESPNOW_SEND_CB_V2   // force (const wifi_tx_info_t *tx_info, status)
