# cyd-tools

Firmware toolkit for the **CYD ESP32-2432S028R** (ESP32-WROOM, 2.8" ILI9341 touch screen, 4 MB flash, no PSRAM).
A launcher in the `factory` partition picks a tool from the SD card, flashes it into `ota_0` and boots it,
so one cheap board becomes a pocket UART / CAN / I2C debugger, a Linux system monitor and a BLE navigation display.

Built with ESP-IDF 4.4 (C), FreeRTOS and LVGL 8.3. [Tiếng Việt: README.vi.md](README.vi.md)

| Launcher | UART terminal | I2C scanner | System monitor |
|---|---|---|---|
| ![Launcher](docs/img/launcher.jpg) | ![UART](docs/img/comm-uart.jpg) | ![I2C](docs/img/comm-i2c.jpg) | ![sysmon](docs/img/sysmon.jpg) |

## Features
- **Launcher with an SD firmware store.** Lists `/sd/fw/*.bin`, compares SHA-256 with the image already in `ota_0` and runs it instantly if it matches. Firmware can be pushed over USB without removing the card (`scripts/cyd-push.py`, CRC32-checked, about 3.5 s at 2 Mbaud).
- **comm: bus debugger**
  - UART terminal with baud auto-detect, and a passive sniff input on IO35.
  - CAN (TWAI + SN65HVD230), 25 kbit/s to 1 Mbit/s with bitrate auto-detect, ID/mask filters, listen-only mode and `cansend`-style TX.
  - I2C address scan.
  - USB pass-through to a PC: a transparent UART bridge, or **slcan** so the board works as a `can0` interface for `candump`.
- **sysmon**: a PC over USB streams CPU (overall and per core), temperature, RAM/swap, GPU (NVIDIA/AMD), network and disk stats. The board draws gauges and 60 s charts.
- **nav**: a BLE peripheral (NimBLE). A phone app sends a local map, a route and turn instructions, and the board draws a heading-up map at about 14 fps.
- **Recovery paths.** An on-screen "← Launcher" button, holding BOOT right after reset, or automatic return to the launcher after 3 crashes or watchdog resets in a row.

## Architecture
The components depend in one direction only, and LVGL is used only inside `cyd_ui`:
```
launcher ──┬─► cyd_link ─► cyd_fwstore ─┐
           └─► cyd_ui (+LVGL) ──────────┼─► cyd_sys ─► cyd_bsp ─► ESP-IDF drivers
tools/*  ──► cyd_ui (+LVGL) ────────────┘
```
| Component | Role |
|---|---|
| `cyd_bsp` | Pin map, ILI9341, XPT2046 touch, RGB LED, backlight |
| `cyd_sys` | NVS, SD mount, `config.json`, SD logging, boot/crash counter, return to launcher |
| `cyd_ui` | LVGL port, 3-point touch calibration, locking, theme, `cyd_init()` |
| `cyd_fwstore` | SD firmware store, SHA-256 compare, flashing to `ota_0`, safe receive (tmp file + CRC32 + rename) |
| `cyd_link` | Line protocol over USB serial (`CYDPING`, `CYDLS`, `CYDPUT`, `CYDRUN`, `CYDBOOT`) |

Partitions: `factory` 1 MB (launcher), `ota_0` 2.9 MB (current tool). To return to the launcher, the firmware erases `otadata`.

## Measured on hardware
- `nav.bin` is 743 KB. About 39 KB of heap stays free with BLE and the UI running.
- Map redraw takes 15–21 ms per frame with 900 points, and about 55 ms with 6,000 points.

## Build and flash
```sh
idf -C launcher   -B launcher/build   build      # ESP-IDF v4.4.8 (Docker wrapper)
idf -C tools/comm -B tools/comm/build build
esptool.py --chip esp32 -p /dev/ttyUSB0 -b 921600 write_flash \
  0x1000 launcher-bootloader.bin 0x8000 launcher-partition-table.bin 0x10000 launcher.bin
scripts/cyd-push.py --run tools/comm/build/comm.bin   # copy a tool to the SD card and run it
```
Prebuilt binaries are attached to the [Releases](../../releases) page. Full pinout, SD layout, protocols and the guide for writing a new tool are in [README.vi.md](README.vi.md) and `docs/`.

## License
MIT
