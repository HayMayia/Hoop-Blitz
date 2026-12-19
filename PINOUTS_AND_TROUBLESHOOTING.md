# OVERDRIVE — HOOP BLITZ · Pinouts & Field Troubleshooting

**HARDWARE RULE (no exceptions):** no 220 Ω resistors, no discrete LEDs, no new
components. Every button uses the ESP32's **internal pull-up** (`INPUT_PULLUP`,
active-LOW). Every display/driver part is a **module with on-board resistors**
(TFT module, TM1637/MAX7219 module, TF-Luna). The only "LEDs" are the boards'
onboard LEDs.

---

## 1. NODE A — 38-pin ESP32 Control Node (COM4 · CP210x)

Runs `control_node_38pin/control_node_38pin.ino`. Operator counter Game Master:
TFT UI + buttons + ESP-NOW + Wi-Fi telemetry.

| Function | GPIO | Direction | Notes |
|---|---|---|---|
| TFT SCK | 18 | out | VSPI default (shared bus) |
| TFT MOSI | 23 | out | VSPI default |
| TFT MISO | 19 | in | shared bus (TFT usually doesn't drive it) |
| TFT CS | 13 | out | any free GPIO OK — 13 keeps strapping pins clean |
| TFT DC | 16 | out | |
| TFT RST | 17 | out | wire to the TFT module RST pin |
| TFT BL | 4 | out | backlight, driven HIGH (`-1` in `config.h` if unused) |
| BTN START/MODE | 32 | in | `INPUT_PULLUP`, to GND. Short = start, hold 0.8 s = toggle 30 s/60 s |
| BTN RESET | 33 | in | `INPUT_PULLUP`, to GND. Abort / back to IDLE |
| BTN SUDDEN-DEATH | 25 | in | `INPUT_PULLUP`, to GND. 1-shot tiebreaker |
| Onboard LED | 2 | out | blinks on ESP-NOW TX/RX activity |

**High-score wipe combo:** in IDLE, hold **START + RESET together for 3 s** →
"HIGH SCORE WIPED". Persisted in NVS (`Preferences`, namespace `hoopblitz`).

**Wiring a button (3 wires, zero resistors):** one leg → GPIO pin, other leg →
any GND pin. That's it — the internal pull-up does the rest.

## 2. NODE B — 30-pin ESP32 Hoop Node (COM3)

Runs `hoop_node_lidar/hoop_node_lidar.ino`. TF-Luna ball detection + court-side
7-segment readout + ESP-NOW.

| Function | GPIO | Direction | Notes |
|---|---|---|---|
| TF-Luna RX (module TX, yellow) | 16 | in | Serial2 RX2, 115200 8N1 |
| TF-Luna TX (module RX, white) | 17 | out | Serial2 TX2 (only needed to configure the module) |
| TF-Luna VCC / GND | — | power | 5 V (red/black). Keep the cable short (<1 m ideal) |
| 7-seg CLK (TM1637) | 26 | out | module has on-board resistors |
| 7-seg DIO (TM1637) | 27 | out | |
| MAX7219 DIN/CLK/CS *(alt.)* | 23/18/5 | out | only when `SEG7_MAX7219` is selected |
| Onboard LED | 2 | out | flashes 80 ms on every valid basket |

### TF-Luna — UART mode (default)
Standard 4-wire: VCC=5 V, GND, TX→GPIO16, RX→GPIO17. Frames: `0x59 0x59`,
distance = bytes 2–3 (cm), strength = bytes 4–5, checksum = sum of first 8
bytes `& 0xFF` — all validated in `lidarChecksumAndParse()`.

### TF-Luna — I2C option (documented alternative)
Uncomment `LIDAR_USE_I2C` in `config.h`. Wire SDA→GPIO21, SCL→GPIO22,
address `0x10`. The sketch then reads register `0x00` (3 bytes: dist_lo,
dist_hi, temp) at 50 Hz instead of parsing UART frames.

## 3. Avoided pins (both boards)
`GPIO0, 12, 15` are boot/flash strapping pins — never used. `GPIO1, 3` are the
USB serial console — never used. `GPIO34-39` are input-only **without** internal
pull-ups — never used for buttons.

---

## 4. Field Checklist — outdoor dusk operation

### A. TF-Luna tuning at dusk (fairy lights, low sun, shiny tinsel)
- Mount the LiDAR so the beam crosses the **net drop zone**, roughly 0.5–1 m
  below the rim, aimed so a falling ball passes through the beam.
- **Ball count = distance < `BASKET_DIST_CM` (default 60).** If the ball isn't
  counting: raise `BASKET_DIST_CM` (e.g. 80). If the *floor* or a standing
  player scores phantom baskets: lower it (e.g. 40) or aim higher into the net.
- **`LIDAR_MIN_STRENGTH` (default 20)** rejects weak returns. At dusk, real
  balls usually report strength ≥ 100. If sunlight noise sneaks in, raise it to
  50–100 and watch the `[SCORE]` serial prints (`strength=`) to pick a value.
- **`COOLDOWN_MS` (default 650)** kills rim-rattle double counts. If a fast
  shooter legitimately scores twice in under 0.65 s, drop it to 450. If net
  sway double-counts, raise it to 800.
- `[LIDAR] UART` silence on Serial = wrong RX/TX wiring (swap 16/17) or 5 V
  missing. `checksum fail` spam = electrical noise on the UART cable → shorten
  it / separate it from motor/ball-return wiring.

### B. ESP-NOW channel mismatch (link LED red / "offline")
Both boards must sit on the **same Wi-Fi channel** as the router Node A joins.
1. Node A prints `[ESPNOW] up on channel N` and `channel=N` every heartbeat —
   that is the truth (the router's channel).
2. Node B prints `[CH] ESP-NOW locked to channel N (SSID scan match)` at boot.
   **If the two numbers differ:**
   - Make sure `WIFI_SSID`/`WIFI_PASSWORD` in `config.h` are correct (Node B
     scans for that exact SSID name).
   - If the router is not at the venue, both fall back to `ESP_NOW_CHANNEL`
     (default 6) — that works too, as long as Node A also can't see the SSID.
   - Router auto-channel-switching mid-event: reboot **Node B** (rescan) or set
     the router to a fixed channel (recommended: 6).
3. Still flaky? Copy the printed MACs into `config.h` (`MAC_CONTROL_NODE`,
   `MAC_HOOP_NODE`) and re-flash both boards — pinned peers are more reliable
   than broadcast. Until then the boards auto-use broadcast (works out of the
   box, slightly less robust).
4. Keep both antennas away from big metal rims / car bodies.

### C. Server timeout handling (dashboard stale / `post_fails` climbing)
- The dashboard marks a node OFFLINE if no event for **15 s**. Node A sends a
  heartbeat every 2 s — but heartbeats are **fire-and-forget**: if the server
  or Wi-Fi hiccups, events are dropped (see `post_drops`) and the game keeps
  playing. Nothing on the court ever waits for the network.
- `SERVER_URL` must be the **home PC's LAN IPv4** (e.g. `http://192.168.1.50:
  8080/api/event`) — not `localhost`, not `127.0.0.1` (those point at the ESP32
  itself from its perspective).
- Windows firewall: allow **inbound TCP 8080** for Node.js on private networks
  when `server_dashboard` starts the first time.
- Verify from any phone/PC on the same Wi-Fi: `http://<lan-ip>:8080/` must load.
- `post_fails` in the heartbeat = TCP connect/POST failures; `post_drops` =
  queue overflow (server down so long the 24-slot queue filled). Both are
  benign for gameplay — the TFT and 7-seg never depend on the server.

### D. Power & environment
- Power both ESP32s from decent 5 V supplies (USB power banks are fine).
  Long thin wires + a TFT backlight dip the rail → random reboots. Keep leads
  short and thick.
- The TF-Luna is a Class-1 940 nm laser — safe, but don't stare into the
  aperture at close range while mounting.

---

## 5. Firmware notes

- **Compile error on `onDataSent`?** Some ESP32 core 3.x builds changed the
  ESP-NOW send-callback signature (`const uint8_t *mac_addr` →
  `const wifi_tx_info_t *tx_info`). The code auto-detects this; if your core
  still disagrees, force the other variant in `config.h`:
  `#define HB_ESPNOW_SEND_CB_V2` (or `_V1`), re-run `UPLOAD_OVERDRIVE.bat`.
- **Edit `config.h` in the repo root only.** The copies inside the sketch
  folders are auto-synced by `UPLOAD_OVERDRIVE.bat` (banner-marked).
- **Zero `delay()` in `loop()`** on both boards — timers are `millis()`-based,
  HTTP runs on a Core-0 FreeRTOS task (Node A), so a dead server can never
  freeze scoring.
- Serial diagnostics are 115200 baud on both boards (menu `[4]`).
