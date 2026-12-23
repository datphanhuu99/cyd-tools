# cyd-tools

Bộ firmware cho board **CYD ESP32-2432S028R** (ESP32-WROOM, 4MB flash, không PSRAM):
một **launcher** (app factory) chọn tool từ thẻ SD, cùng các tool chạy trong `ota_0`.

| Thư mục | Nội dung |
|---|---|
| `components/cyd_common` | Màn ILI9341 + touch XPT2046 + LVGL 8.3, SD, `/sd/config.json`, log, `cyd_return_to_launcher()` |
| `launcher/` | App factory: liệt kê `/sd/fw/*.bin`, chép vào `ota_0` (thanh tiến trình, verify), reboot. File trùng SHA256 với fw đang trong `ota_0` (đánh dấu ✓) thì chạy luôn, không ghi flash lại |
| `tools/comm/` | UART / CAN (TWAI) / I2C scan → `comm.bin` |
| `partitions.csv` | Bảng phân vùng chung (mọi app dùng chung) |
| `sd-example/` | Mẫu nội dung thẻ SD |

## Phân vùng
| Tên | Offset | Size |
|---|---|---|
| nvs | 0x9000 | 16K |
| otadata | 0xd000 | 8K |
| phy_init | 0xf000 | 4K |
| factory (launcher) | 0x10000 | 1M |
| ota_0 (tool) | 0x110000 | 2.9M |

Cơ chế: launcher ghi tool vào `ota_0` rồi `esp_ota_set_boot_partition(ota_0)`. Về launcher =
xoá `otadata` (bootloader không thấy otadata hợp lệ → chạy factory). Các đường về:
- nút **← Launcher** trên màn hình tool (`cyd_return_to_launcher()`),
- **giữ BOOT (IO0) ~0.2 s trong 1 s đầu sau khi khởi động** (nhấn RST, thả RST, rồi giữ BOOT;
  giữ BOOT *trong lúc* reset sẽ vào chế độ nạp ROM),
- tool crash/WDT 3 lần liên tiếp → tự về launcher,
- cứu hộ cuối cùng: `esptool.py -p /dev/ttyUSB0 erase_region 0xd000 0x2000`.

## Nạp lần đầu (launcher)
```sh
cd /mnt/workspace/datphan/project/_out/esp
esptool.py --chip esp32 -p /dev/ttyUSB0 erase_flash      # xoá sạch (gồm otadata)
esptool.py --chip esp32 -p /dev/ttyUSB0 -b 921600 write_flash \
  --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x1000 launcher-bootloader.bin 0x8000 launcher-partition-table.bin 0x10000 launcher.bin
```
Hoặc trong repo: `idf -C launcher -B launcher/build -p /dev/ttyUSB0 flash`.

## Thẻ SD (FAT32)
```
/sd/config.json      # tuỳ chọn, xem sd-example/config.json
/sd/fw/comm.bin      # chép từ _out/esp/comm.bin
/sd/<tool>/log/NNNN.txt   # tool tự ghi, file mới mỗi lần chạy
```
`config.json`: khoá ở gốc áp cho mọi app, khoá trong object `"<tool>"` ghi đè cho tool đó.
`lcd_madctl` (mặc định `0x68` landscape, đã kiểm trên ESP32-2432S028R), `lcd_invert`, `touch_*` để hiệu chỉnh cảm ứng.

**Hiệu chỉnh cảm ứng**: lần đầu khởi động (hoặc giữ tay trên màn lúc khởi động, hoặc nút ⚙ trong launcher) hiện màn hiệu chỉnh 3 điểm. Hệ số lưu NVS (`cyd_touch/cal`), dùng chung mọi tool và được ưu tiên hơn `touch_*` trong config.json.

## Tool comm — sơ đồ chân
Chỉ một chế độ chạy tại một thời điểm; **đổi tab = nhả chân** của chế độ cũ.

| Chân CYD | Đầu nối | UART | CAN (SN65HVD230) | I2C |
|---|---|---|---|---|
| IO22 | CN1 / P3 | TX → RX thiết bị | TWAI TX → **D** (TXD) | SCL |
| IO27 | CN1 | RX ← TX thiết bị | TWAI RX ← **R** (RXD) | SDA |
| IO35 | P3 (chỉ input) | RX thay thế (tick `RX=IO35`, nghe lén) | — | — |
| 3V3 / GND | CN1 | GND chung | VCC 3V3, GND; CANH/CANL ra bus | VCC, GND, pull-up 4k7 |

> P3 có IO21 = đèn nền màn hình, không nối gì vào. IO22 trên P3 là cùng chân với CN1.

- UART: 8N1, chọn baud hoặc **Auto** (thử từng baud, chấm điểm theo tỉ lệ ký tự in được — cần thiết bị đang gửi text), gửi lệnh (+CRLF).
- CAN: bitrate 25k…1M hoặc **Auto** (listen-only từng bitrate, nhận frame không lỗi bus), lọc ID/mask hex
  (mask=0 → nhận hết; ID > 0x7FF → lọc ID mở rộng), tick `L` = listen-only (không ACK),
  gửi kiểu cansend: `123#DEADBEEF`, `1ABCDEF0#01` (ID > 3 ký tự = 29 bit), `123#R` (RTR). Cần tắt `L` để gửi.
- I2C: quét 0x08–0x77 ở 100 kHz, in bảng địa chỉ.
- Mọi dữ liệu RX/TX + trạng thái ghi vào `/sd/comm/log/NNNN.txt`.

## Build
Xem `AGENTS.md`.

## Chuyển tiếp về PC (comm, nút USB góc trên-phải)
Trạng thái nút được nhớ qua reset (mở cổng serial trên PC thường reset board). Khi bật, log ESP bị chặn.
- **UART**: cầu nối trong suốt PC ↔ thiết bị, mở `/dev/ttyUSB0` ở `pc_baud` (mặc định 115200, đặt trong `{"comm": {"pc_baud": 921600}}`).
- **CAN**: slcan/Lawicel (S2–S8, O/L/C, t/T/r/R, V/F/N). Linux:
  ```
  sudo slcand -o -s6 -t hw -S 115200 /dev/ttyUSB0 can0 && sudo ip link set can0 up
  candump can0
  ```

## Đẩy firmware vào thẻ SD qua cáp USB (không rút thẻ)
Launcher nhận file qua USB-serial (UART0), ghi vào `/sd/fw/`, kiểm tra CRC32. Cần `pip install pyserial esptool`.
```
scripts/cyd-push.py tools/comm/build/comm.bin        # chép vào /sd/fw/comm.bin (~7 s ở 921600)
scripts/cyd-push.py --run tools/comm/build/comm.bin  # chép rồi nạp + chạy (fw trùng SHA thì chạy luôn)
scripts/cyd-push.py --ls                             # liệt kê, * = đang nằm trong flash
```
Script dùng esptool xoá `otadata` để đưa board về launcher (`--no-reset` nếu đang ở launcher sẵn).
Giao thức (dòng lệnh, xem `launcher/main/main.c`): `CYDPING`, `CYDBAUD`, `CYDLS`, `CYDPUT <tên> <size> <crc32>`, `CYDRUN <tên>`.
