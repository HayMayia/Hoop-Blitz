# OVERDRIVE — HOOP BLITZ

**OVERDRIVE: THE BEST OF THE BEST — FOOD, GAMES AND A WHOLE LOT OF FUN.**
Wireless two-ESP32 basketball scoring system: TF-Luna LiDAR ball detection,
ESP-NOW link, TFT arcade UI, court-side 7-segment readout, and a live
retro-arcade web dashboard for the high-score board.

## Quick start

1. **Edit `config.h`** (repo root — the only file you edit):
   `WIFI_SSID`, `WIFI_PASSWORD`, `SERVER_URL` (your home PC's LAN IP).
2. **Double-click `UPLOAD_OVERDRIVE.bat`** → menu `[1]` (Node A, COM4) and
   `[2]` (Node B, COM3). It installs arduino-cli/ESP32 core/libs if needed,
   syncs `config.h` + `shared_protocol.h` into both sketches, compiles and
   flashes.
3. **Open Serial Monitor** (menu `[4]`, 115200) on both boards, copy each
   MAC address into `config.h` (`MAC_CONTROL_NODE`, `MAC_HOOP_NODE`) and
   re-upload. (Optional — broadcast pairing already works on first flash.)
4. **Start the dashboard** (menu `[5]`) → http://localhost:8080/

## Layout

| Path | What |
|---|---|
| `config.h` | Single source of truth: Wi-Fi, server, MACs, channel, timings, pins, driver toggles |
| `shared_protocol.h` | ESP-NOW `struct_message` + commands/flags (identical on both boards) |
| `control_node_38pin/` | Node A (38-pin, COM4): TFT UI, buttons, game state machine, Wi-Fi telemetry |
| `hoop_node_lidar/` | Node B (30-pin, COM3): TF-Luna detection, 7-segment, ESP-NOW |
| `server_dashboard/` | Node.js Express receiver + live OVERDRIVE dashboard |
| `UPLOAD_OVERDRIVE.bat` | One-click Windows flasher / monitor / server launcher |
| `PINOUTS_AND_TROUBLESHOOTING.md` | Pin tables + dusk/channel/server field guide |

## Gameplay

- **START** = 30 s round (hold 0.8 s in IDLE to toggle 60 s) · **SD** = 1-shot
  sudden-death tiebreaker · **RESET** = abort.
- Session High Score survives power cycles. **HOLD START+RESET 3 s** in IDLE
  to wipe the board for a new shift.
- Zero `delay()` in `loop()` anywhere; telemetry runs on a Core-0 FreeRTOS
  queue so the game never freezes when the network hiccups.
