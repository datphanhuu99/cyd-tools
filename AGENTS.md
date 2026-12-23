# AGENTS.md — cyd-tools

Mục đích: launcher + tool firmware cho CYD ESP32-2432S028R. Xem README.md (phân vùng, sơ đồ chân).

Stack: ESP-IDF v4.4.8 (C), LVGL 8.3 qua IDF component manager (`components/cyd_common/idf_component.yml`).

## Build (chạy ở gốc repo — wrapper chỉ mount thư mục hiện tại vào Docker)
```sh
idf -C launcher   -B launcher/build   build
idf -C tools/comm -B tools/comm/build build
# chép ra _out
O=/mnt/workspace/datphan/project/_out/esp
cp launcher/build/bootloader/bootloader.bin $O/launcher-bootloader.bin
cp launcher/build/partition_table/partition-table.bin $O/launcher-partition-table.bin
cp launcher/build/launcher.bin $O/ && cp tools/comm/build/comm.bin $O/
```
`idf` = `~/.local/bin/idf` (image `builder-esp:v4.4.8`). Sửa `sdkconfig.defaults` → xoá `<app>/sdkconfig` rồi build lại.

## Thêm tool mới
Copy `tools/comm` → `tools/<tên>`, đổi `project(<tên>)`, gọi `cyd_init("<tên>")` + `cyd_launcher_button()`.
Giữ chung `partitions.csv`; app phải ≤ 2.9MB (ota_0).

## Lệch chuẩn
- Không lint/format tự động (chưa có `.clang-format` chung cho ESP); style 4 space, K&R.
- Không có test tự động: kiểm chứng = build sạch + test tay trên board.
- Chữ trên màn hình là tiếng Anh/không dấu vì font Montserrat của LVGL không có glyph tiếng Việt.
