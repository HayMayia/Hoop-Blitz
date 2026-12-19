/* =========================================================================
 * OVERDRIVE — HOOP BLITZ  |  shared_protocol.h  (SINGLE SOURCE OF TRUTH)
 * =========================================================================
 * Identical on BOTH boards (Node A 38-pin + Node B 30-pin).
 * Defines the ESP-NOW packet, commands, flags and the ESP32 Arduino core
 * 3.x+ callback signature gates. Keep this file C++-POD-safe: it is sent
 * raw over the air.  UPLOAD_OVERDRIVE.bat syncs it into both sketch folders.
 * ========================================================================= */
#pragma once

#include <stdint.h>
#include <string.h>

/* ---- ESP32 Arduino core version detection (for callback signatures) ---- */
#if defined(__has_include)
#  if __has_include(<esp_arduino_version.h>)
#    include <esp_arduino_version.h>
#  endif
#endif

/* Recv callback:
 *   core 3.x+  : void cb(const esp_now_recv_info_t *info, const uint8_t *d, int n)
 *   core 2.x   : void cb(const uint8_t *mac, const uint8_t *d, int n)          */
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
#  define HB_ESPNOW_RECV_V2 1
#endif

/* Send callback:
 *   classic    : void cb(const uint8_t *mac_addr, esp_now_send_status_t st)
 *   new (IDF 5.4+ / some core 3.3+): void cb(const wifi_tx_info_t *tx_info, ...)
 * Auto-pick with the override in config.h winning if defined.               */
#if !defined(HB_ESPNOW_SEND_CB_V1) && !defined(HB_ESPNOW_SEND_CB_V2)
#  if defined(ESP_ARDUINO_VERSION) && defined(ESP_ARDUINO_VERSION_VAL)
#    if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 3, 0)
#      define HB_ESPNOW_SEND_CB_V2
#    else
#      define HB_ESPNOW_SEND_CB_V1
#    endif
#  else
#    define HB_ESPNOW_SEND_CB_V1
#  endif
#endif

/* =========================================================================
 * PACKET  (17 bytes, packed — identical layout on both sketches)
 * =========================================================================
 *  packet_type   : PacketType below (what this message is)
 *  command       : Command below (meaningful for PKT_CMD / PKT_STATE)
 *  score         : absolute score of the sending node's counter
 *  score_delta   : baskets in THIS event (usually 1)
 *  timer_sec     : seconds shown/remaining (countdown 3..1, round timer)
 *  seq_id        : per-node rolling sequence number (loss diagnostics)
 *  lidar_dist_cm : last valid TF-Luna distance in cm
 *  flags         : FlagBits below
 *  timestamp_ms  : sender's millis() at send time
 * ========================================================================= */
typedef struct __attribute__((packed)) {
  uint8_t  packet_type;
  uint8_t  command;
  uint16_t score;
  uint8_t  score_delta;
  uint16_t timer_sec;
  uint16_t seq_id;
  uint16_t lidar_dist_cm;
  uint16_t flags;
  uint32_t timestamp_ms;
} struct_message;

/* What kind of packet is this */
enum PacketType : uint8_t {
  PKT_CMD       = 1,   // Node A -> Node B state command
  PKT_SCORE     = 2,   // Node B -> Node A: a valid basket happened
  PKT_HEARTBEAT = 3,   // both directions: liveness + sensor health
  PKT_STATE     = 4,   // Node A -> Node B periodic state refresh
  PKT_ACK       = 5    // reserved
};

/* Commands (Node A -> Node B). Exactly the stall command set. */
enum Command : uint8_t {
  CMD_NONE         = 0,
  CMD_IDLE         = 1,  // park: display "---", ignore all shots
  CMD_START_GAME   = 2,  // standard round (timer_sec>0 & !ACTIVE = countdown)
  CMD_STOP_GAME    = 3,  // round over: display "End"
  CMD_RESET        = 4,  // clear score, back to IDLE
  CMD_SUDDEN_DEATH = 5   // 1-shot tiebreaker (same countdown rules as START)
};

/* flags bitmask */
enum FlagBits : uint16_t {
  FLAG_NEW_HIGH     = 0x0001,  // game over: session high score beaten
  FLAG_LIDAR_OK     = 0x0002,  // TF-Luna frames fresh + checksum clean
  FLAG_WIFI_OK      = 0x0004,  // Node A: Wi-Fi associated
  FLAG_B_ONLINE     = 0x0008,  // Node A: heard Node B recently
  FLAG_SD_MODE      = 0x0010,  // SUDDEN_DEATH active
  FLAG_GAME_ACTIVE  = 0x0020,  // shots accepted (ACTIVE or SUDDEN_DEATH)
  FLAG_STREAK       = 0x0040   // combo/streak currently hot
};

/* =========================================================================
 * SMALL SHARED HELPERS
 * ========================================================================= */

// true when a MAC is all 0x00 or all 0xFF -> treat as "broadcast, not pinned"
inline bool macIsPlaceholder(const uint8_t *mac) {
  bool allZero = true, allFF = true;
  for (uint8_t i = 0; i < 6; i++) {
    if (mac[i] != 0x00) allZero = false;
    if (mac[i] != 0xFF) allFF = false;
  }
  return allZero || allFF;
}

inline void macToString(const uint8_t *mac, char *out /* >=18 bytes */) {
  static const char hexd[] = "0123456789ABCDEF";
  for (uint8_t i = 0; i < 6; i++) {
    out[i * 3]     = hexd[(mac[i] >> 4) & 0x0F];
    out[i * 3 + 1] = hexd[mac[i] & 0x0F];
    out[i * 3 + 2] = (i < 5) ? ':' : '\0';
  }
}
