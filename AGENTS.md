# AGENTS.md — cyd-tools

Mục đích: launcher + tool firmware cho CYD ESP32-2432S028R. Xem README.md (phân vùng, sơ đồ chân).

Stack: ESP-IDF v4.4.8 (C), LVGL 8.3 qua IDF component manager (`components/cyd_ui/idf_component.yml`).

## Cấu trúc
`components/`: `cyd_bsp` (chân, màn, touch thô, LED) → `cyd_sys` (NVS, SD, config, log, boot) →
`cyd_ui` (LVGL, hiệu chỉnh, `cyd.h`/`cyd_init`) ; `cyd_fwstore` (kho /sd/fw, nạp ota_0) → `cyd_link` (giao thức USB).
`cyd_settings` (NVS theo namespace), `cyd_audio` (DAC2 GPIO26 + spool; trả GPIO25 cho touch), `cyd_net` (Wi-Fi STA+AP, captive portal, web cài đặt chung; `cyd_net_ui.c` là màn LVGL, dựa vào cyd_ui).
Phụ thuộc một chiều, chỉ `cyd_ui` (và `cyd_net_ui.c` qua cyd_ui) include LVGL. Mọi tool bật `cyd_link` (PC luôn CYDPING/CYDBOOT được); lệnh riêng qua `cb.line`. Sơ đồ + hướng dẫn tool mới: README.
`launcher/` (UI trên fwstore + link), `tools/<tên>/`, `scripts/cyd-push.py`, `scripts/sysmon-host.py` (phải tương thích dây với `cyd_link`). Python: ruff sạch.

## Build (chạy ở gốc repo — wrapper chỉ mount thư mục hiện tại vào Docker)
```sh
idf -C launcher   -B launcher/build   build
idf -C tools/comm -B tools/comm/build build
idf -C tools/sysmon -B tools/sysmon/build build
idf -C tools/gemini -B tools/gemini/build build   # cần Wi-Fi + API key (serial: key/wifi)
idf -C tools/nav  -B tools/nav/build  build   # demo: sdkconfig có CONFIG_NAV_DEMO=y, -B tools/nav/build-demo
# chép ra _out
O=/mnt/workspace/datphan/project/_out/esp
cp launcher/build/bootloader/bootloader.bin $O/launcher-bootloader.bin
cp launcher/build/partition_table/partition-table.bin $O/launcher-partition-table.bin
cp launcher/build/launcher.bin $O/ && cp tools/comm/build/comm.bin tools/nav/build/nav.bin tools/gemini/build/gemini.bin tools/sysmon/build/sysmon.bin $O/
```
`idf` = `~/.local/bin/idf` (image `builder-esp:v4.4.8`). Sửa `sdkconfig.defaults` → xoá `<app>/sdkconfig` rồi build lại.

## Thêm tool mới
Xem README "Viết tool mới". Giữ chung `partitions.csv`; app phải ≤ 2.9MB (ota_0).

## Kiểm trên board (/dev/ttyUSB0)
Nạp launcher: `idf -C launcher -B launcher/build -p /dev/ttyUSB0 flash` (không `erase-flash`: NVS giữ hiệu chỉnh touch).
`scripts/cyd-push.py --ls`, `scripts/cyd-push.py --run tools/comm/build/comm.bin`. Board in `CYDT ready|flash|ota0sha|crc32`
(thời gian/heap) lên UART0. Launcher build với newlib nano: không dùng `%lld`/`%f` trong printf/log.

## Test UI/UX
UI là màn LCD 2.8" trên board (launcher LVGL). Chụp: ảnh điện thoại/camera chụp màn; app Android `android/` (CYD Nav) build bằng `/mnt/workspace/datphan/project/_docker/build.sh cyd-nav`, chụp bằng `adb exec-out screencap -p > shot.png`.

## Bỏ qua khi đọc
`*/build/`, `*/build-demo/`, `managed_components/`, `sdkconfig` (sinh), `.ruff_cache/`, `android/**/build/`.

## Lệch chuẩn
- Không lint/format tự động (chưa có `.clang-format` chung cho ESP); style 4 space, K&R.
- Không có test tự động: kiểm chứng = build sạch + test tay trên board.
- Chữ trên màn hình là tiếng Anh/không dấu vì font Montserrat của LVGL không có glyph tiếng Việt.
