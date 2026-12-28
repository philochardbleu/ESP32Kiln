# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

ESP32Kiln is a PID temperature controller for high-temperature applications (ceramics, glass fusing, etc.) running on ESP32. It provides both LCD and web interfaces, CSV logging, NTP sync, OTA updates, and safety features (thermal runaway, probe failure, relay failure detection).

## Build & Flash

This is an **Arduino IDE sketch** — there is no Makefile or CLI build system.

1. **Compile & flash firmware:** Open `ESP32Kiln.ino` in Arduino IDE, select ESP32 board, Upload.
2. **Upload SPIFFS data** (web UI, config, programs): `Tools > ESP32 Sketch Data Upload` (requires [ESP32FS plugin](https://github.com/me-no-dev/arduino-esp32fs-plugin) in `~/Arduino/tools/`).
3. **Production build:** Set `#define DEBUG false` in [ESP32Kiln.ino](ESP32Kiln.ino) (line ~53) before flashing — otherwise serial debug output is enabled.

**Required ESP32 framework version:** 3.x (PIDKiln v1.5+)

**Required libraries** (not all in Library Manager — install manually):
- [ESPAsyncWebServer](https://github.com/me-no-dev/ESPAsyncWebServer) + [AsyncTCP](https://github.com/me-no-dev/AsyncTCP)
- [PID_v1](https://github.com/br3ttb/Arduino-PID-Library/)
- [PID_AutoTune_v0](https://github.com/tom131313/Arduino-PID-AutoTune-Library) — this variant only (5-argument constructor); copy its `PID_AutoTune_v0` folder
- [u8g2](https://github.com/olikraus/u8g2) (LCD driver)
- [Syslog](https://github.com/arcao/Syslog)
- [espMqttClient](https://github.com/bertmelis/espMqttClient) (MQTT, Home Assistant)
- [EmonLib](https://github.com/openenergymonitor/EmonLib) (optional, for power meter)

## Architecture

All `.ino` files compile as a **single Arduino sketch**. `ESP32Kiln.h` is the shared header with all global variables, pin definitions, enums, and struct definitions — every module reads/writes these globals directly.

### Module responsibilities

| File | Role |
|------|------|
| [ESP32Kiln.ino](ESP32Kiln.ino) | `setup()` orchestration; `loop()` is empty — FreeRTOS task takes over |
| [ESP32Kiln.h](ESP32Kiln.h) | All globals, pin `#define`s, struct/enum definitions |
| [ESP32Kiln_program.ino](ESP32Kiln_program.ino) | Core PID state machine, timer ISR (`onTimer()` every 500ms), program step execution |
| [ESP32Kiln_http.ino](ESP32Kiln_http.ino) | Async web server, template rendering, REST-like API endpoints, OTA |
| [ESP32Kiln_LCD.ino](ESP32Kiln_LCD.ino) | All LCD rendering and menu system (largest file, ~1028 lines) |
| [ESP32Kiln_addons.ino](ESP32Kiln_addons.ino) | Thermocouple module reads over HSPI (MAX31856/MAX31855/MAX6675), relay control (SSR/EMR) |
| [ESP32Kiln_sensor.h](ESP32Kiln_sensor.h) | Sensor data decoding, temperature limits, heating supervision — no Arduino dependency, tested by `test/run.sh` |
| [ESP32Kiln_input.ino](ESP32Kiln_input.ino) | Rotary encoder interrupt handler, button detection |
| [ESP32Kiln_net.ino](ESP32Kiln_net.ino) | WiFi setup, NTP sync, OTA initialization |
| [ESP32Kiln_prefs.ino](ESP32Kiln_prefs.ino) | INI-format config file read/write from SPIFFS |
| [ESP32Kiln_logs.ino](ESP32Kiln_logs.ino) | CSV log file creation, rotation, index generation |
| [ESP32Kiln_mqtt.ino](ESP32Kiln_mqtt.ino) | MQTT reporting, commands and Home Assistant discovery, in its own task |
| [ESP32Kiln_autopid.ino](ESP32Kiln_autopid.ino) | PID auto-tune via relay oscillation (Ziegler-Nichols) |

### Runtime concurrency

- **Timer ISR** (`onTimer()`, 500ms): samples thermocouples, runs PID, toggles SSR relay
- **FreeRTOS program task**: state machine waiting on semaphore, executes firing program steps
- **Async HTTP server**: non-blocking, runs on separate core/task
- **MQTT task** (core 1): all broker traffic; exchanges only a snapshot and a pending command with the program task (`mqtt_loop()`)
- **Encoder ISR**: interrupt-driven, updates LCD state

The watchdog timer is explicitly disabled in `setup()` to prevent false resets from AsyncTCP.

### SPIFFS filesystem layout

```
/etc/pidkiln.conf       # Main INI config (WiFi, PID params, safety limits)
/programs/*.txt         # Firing programs (temp:ramp_min:dwell_min per line)
/logs/YYMMDD_HHMMSS.csv # Runtime CSV logs (auto-generated)
/data/*.html, /js/, /css/  # Web UI assets
/PIDKiln_vars.json      # Template for API JSON responses
```

## Configuration

Hardware pins are `#define`d at the top of [ESP32Kiln.h](ESP32Kiln.h):
- **VSPI** → LCD (MOSI=23, MISO=19, CLK=18, CS=5)
- **HSPI** → thermocouple modules (MOSI=13, MISO=12, CLK=14, CS=27 primary, CS=15 secondary)
- Relays: SSR=GPIO19, EMR=GPIO21, Alarm=GPIO26
- Encoder: Button=GPIO32, S1=GPIO35, S2=GPIO34

Runtime config is in `data/etc/pidkiln.conf` (INI format). Edit this file before running `ESP32 Sketch Data Upload`. Key settings:
- `WiFi_SSID` / `WiFi_Password` — required for network features
- `PID_Kp`, `PID_Ki`, `PID_Kd` — PID tuning parameters
- `MAX_Temperature` — hard safety ceiling (default 1350°C)
- `Thermal_Runaway` — minutes of heating without temperature rise before abort (0 = disabled)
- `Thermocouple_Module`, `Thermocouple_Type` — must match the hardware; they also limit the maximum temperature

## Kiln Program File Format

```
# Comment lines start with #
# Steps: target_temp_C:ramp_time_minutes:dwell_time_minutes
95:30:20
600:100:30
```

Max 40 steps per program, max 10KB file size.
