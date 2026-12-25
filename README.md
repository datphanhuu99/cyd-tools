# cyd-tools

Bộ firmware cho board **CYD ESP32-2432S028R** (ESP32-WROOM, 4MB flash, không PSRAM):
một **launcher** (app factory) chọn tool từ thẻ SD, cùng các tool chạy trong `ota_0`.

| Thư mục | Nội dung |
|---|---|
| `components/cyd_bsp` | Phần cứng: sơ đồ chân, ILI9341, XPT2046 (đọc thô), LED RGB, đèn nền. Không LVGL/SD |
| `components/cyd_sys` | NVS, mount SD, `/sd/config.json`, log SD, `cyd_return_to_launcher()`, đếm crash, giữ BOOT, ota_0 |
| `components/cyd_ui` | LVGL 8.3: flush, touch + hiệu chỉnh (NVS), khoá, task, theme, nút ← Launcher; `cyd.h` + `cyd_init()` |
| `components/cyd_fwstore` | Kho `/sd/fw/*.bin`: SHA256 so với ota_0, nạp file → ota_0, nhận file (tmp + CRC32 + rename). Không LVGL |
| `components/cyd_link` | Giao thức USB-serial `CYD*` (cho `scripts/cyd-push.py`), app nhận sự kiện qua callback. Không LVGL |
| `launcher/` | App factory: chỉ còn UI (danh sách, xác nhận, thanh tiến trình). File trùng SHA256 với fw trong `ota_0` (✓) thì chạy luôn |
| `tools/comm/` | UART / CAN (TWAI) / I2C scan → `comm.bin` |
| `tools/nav/` | Màn dẫn đường BLE (bản đồ heading-up từ điện thoại) → `nav.bin` |
| `tools/sysmon/` | Màn thông số máy Linux (CPU/nhiệt/RAM/GPU/mạng/đĩa) qua cáp USB, PC chạy `scripts/sysmon-host.py` → `sysmon.bin` |
| `tools/pomo/` | Đồng hồ Pomodoro có mèo, báo nghỉ bằng nhạc, giờ NTP qua Wi-Fi → `pomo.bin` |
| `partitions.csv` | Bảng phân vùng chung (mọi app dùng chung) |
| `sd-example/` | Mẫu nội dung thẻ SD |

## Phân lớp component
Phụ thuộc một chiều (trên dùng dưới, không ngược lại):
```
launcher ──┬─► cyd_link ─► cyd_fwstore ─┐
           └─► cyd_ui (+LVGL) ──────────┼─► cyd_sys ─► cyd_bsp ─► driver ESP-IDF
tools/comm ──► cyd_ui (+LVGL) ──────────┘   (cyd_ui gọi cả cyd_bsp trực tiếp)
```
- **bsp** chỉ biết chân và chip; **sys** biết SD/NVS/boot; **ui** là chỗ duy nhất có LVGL.
- **fwstore**/**link** không đụng LVGL: launcher truyền callback (`status`, `changed`, `run`) để tự vẽ.
  Vì vậy có thể dùng kho firmware / giao thức USB ở app không màn hình, hoặc viết UI khác.
- `cyd_link` chiếm UART0. Tool nào cần UART0 cho việc khác (comm: cầu nối PC/slcan) thì không bật link;
  tool khác có thể bật để `CYDBOOT` (về launcher) và `CYDLS`/`CYDPUT` chạy cả khi đang ở tool
  (`CYDRUN` trả `ERR not launcher` nếu app không cấp callback `run`).
- `cyd_link_cfg_t.id` → `CYDPING` trả `PONG <id>` (launcher: `PONG`); `cyd_link_cfg_t.line` nhận các dòng
  không phải lệnh `CYD*` đã biết (≤ 1024 B, vd `CYDSYS {...}` của sysmon) — dùng chung UART, không viết lại driver.

## Viết tool mới
1. Copy `tools/comm` → `tools/<tên>`, đổi `project(<tên>)` trong `CMakeLists.txt`, xoá `build/`, `sdkconfig`.
2. `main/CMakeLists.txt`: `REQUIRES cyd_ui` (+ `cyd_fwstore cyd_link` nếu cần, + driver ESP-IDF dùng tới, vd `nvs_flash`).
3. `app_main`:
   ```c
   #include "cyd.h"
   void app_main(void) {
       ESP_ERROR_CHECK(cyd_init("<tên>"));     // NVS, thoát crash/BOOT, SD, config, log, màn, touch, LVGL
       cyd_lock(-1);
       cyd_launcher_button(lv_scr_act());       // nút "← Launcher"
       /* ... dựng UI ... */
       cyd_unlock();
       /* tuỳ chọn, nếu không dùng UART0: cyd_link_start(&(cyd_link_cfg_t){0}); -> có CYDBOOT */
   }
   ```
4. Mọi lệnh `lv_*` ngoài callback LVGL phải nằm giữa `cyd_lock()`/`cyd_unlock()`. Config: `cyd_cfg_int("key", def)`
   đọc `{"<tên>": {"key": ...}}` rồi tới gốc. Log: `cyd_log_printf()`.
5. App ≤ 2.9 MB (ota_0), giữ chung `partitions.csv`.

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
  (mask=0 → nhận hết; ID > 0x7FF → lọc ID mở rộng), tick `Chi nghe` = listen-only (không ACK),
  gửi kiểu cansend: `123#DEADBEEF`, `1ABCDEF0#01` (ID > 3 ký tự = 29 bit), `123#R` (RTR). Cần tắt `Chi nghe` để gửi.
  Màn hình có 2 kiểu xem (nút **LOG/ID**): bảng theo ID (mặc định: `ID  DATA  frame/s`, tối đa 128 ID, vẽ 2 lần/s)
  và LOG chạy dòng (mỗi 200 ms; tới dày quá thì chỉ hiện 8 frame cuối, phần bỏ qua ghi `... +N frame`). Thanh trên: `1000k 7800/s mat 0 loi 0` =
  frame/s, frame mất ở driver, lỗi bus; thêm `SD-n` / `PC-n` khi thẻ hoặc USB không kịp (chỉ mất ở log/PC, bảng vẫn đếm đủ).
  **REC** (đỏ = đang ghi): ghi mọi frame nhận được ra file mới `/sd/comm/can/NNNN.log`, dạng `candump -L`:
  `(12.345678) can0 123#DEADBEEF`. Không bật REC thì frame CAN nhận được không ghi ra thẻ. Đổi tab/Stop = đóng file.
  Nhận (`can_rx_task`, core 0) tách khỏi UI/SD/USB; `can_mon.c` không phụ thuộc ESP-IDF, biên dịch test được trên PC.
- I2C: quét 0x08–0x77 ở 100 kHz, in bảng địa chỉ.
- Dữ liệu UART, frame CAN gửi đi + trạng thái ghi vào `/sd/comm/log/NNNN.txt`.
- **Cấu hình** (nút ⚙, mỗi tab UART/CAN một bảng): bấm ✓ để đóng và lưu vào NVS, khởi động lại vẫn còn; đang chạy thì tự chạy lại
  với cấu hình mới. **Xuat SD** ghi `/sd/comm/config.json`, chép mục `comm` sang `/sd/config.json` để làm mặc định cho board khác
  (`can_kbps`, `can_listen`, `can_id`, `can_mask`, `can_table`, `uart_baud`, `uart_rx35`, `uart_crlf`; 0 = Auto). NVS được ưu tiên hơn.

## Tool nav — dẫn đường qua BLE
Không dùng chân ngoài. Điện thoại (app `android/` hoặc `scripts/nav-sim.py`) gửi bản đồ cục bộ, lộ trình, vị trí/hướng,
chỉ dẫn rẽ theo `docs/nav-protocol.md`; CYD chỉ vẽ.
- BLE peripheral NimBLE (controller chỉ BLE, trả RAM Classic), tên `CYD-Nav`, MTU 247, RX Write-Without-Response,
  TX Notify. Gói được ghép trong task riêng (callback NimBLE chỉ đẩy vào hàng đợi). Mất kết nối → quảng bá lại,
  giữ bản đồ cũ, hiện "Waiting for phone (CYD-Nav)". HELLO gửi khi điện thoại bật notify TX; ZOOM khi bấm nút.
- Bản đồ heading-up, marker ở (160,175), bán kính 100/200/500 m (nút góc dưới phải) = từ marker tới mép dưới
  thanh thông tin. Vẽ thẳng vào buffer từng phần của LVGL (`LV_EVENT_DRAW_MAIN` + `lv_draw_line`), không canvas.
  Lọc đoạn ngoài khung + cắt Liang-Barsky. Vẽ lại khi có POS, tối đa ~14 fps.
- Kho: pool 8000 điểm đường / 1500 way / 3000 điểm lộ trình (heap, ~50 KB). Bản mới ghi sau bản đang vẽ, đổi khi
  MAP_END (không nháy) nếu cũ + mới ≤ 8000 điểm; không thì bỏ bản cũ sớm.
- Thanh trên: mũi tên rẽ, khoảng cách tới điểm rẽ, tên đường, còn lại/ETA. Dưới trái: trạng thái BLE, tốc độ, ← Launcher.
- Config: `{"nav": {"zoom": 200, "nav_demo": 0}}`. Log heap/thời gian vẽ mỗi 10 s ra UART0 + `/sd/nav/log/`.
- Số đo (board thật): `nav.bin` 743 KB (ota_0 2.9 MB). Heap rảnh sau BLE+UI ~39 KB (min ~30 KB).
  Vẽ: ~15–21 ms/khung với 900 điểm, ~55 ms với 6068 điểm ở zoom 200.
- **Demo không cần điện thoại**: `"nav_demo": 1` trong config.json, hoặc build với `CONFIG_NAV_DEMO=y`
  (menuconfig "CYD Nav"); bơm cùng cảnh giả lập với nav-sim vào hàng đợi gói.
- **Giả lập điện thoại trên PC** (cần adapter BLE, `pip install bleak`):
  ```sh
  scripts/nav-sim.py                         # lưới phố 100 m, lộ trình chữ L, POS 5 Hz, lặp mãi
  scripts/nav-sim.py --laps 2 --grid 50 --half 1350 --chunk 242   # ~6000 điểm: thử giới hạn + đổi bản đồ
  ```
  In HELLO / ZOOM / ACK_MAP nhận từ CYD. BlueZ hay báo MTU 23 → gói 18 B (chậm); CYD log `mtu 247` thì ép `--chunk 242`.

## Tool sysmon — thông số PC qua cáp USB
Không dùng chân ngoài. PC Linux chạy `scripts/sysmon-host.py`, mỗi giây gửi một dòng `CYDSYS {json}` qua CH340/UART0
(115200); giao thức ở `docs/sysmon-protocol.md`, mọi trường đều tuỳ chọn.
- Trang tổng quan: 2 cung CPU % và nhiệt CPU (xanh → vàng → đỏ: CPU 60/85 %, nhiệt 65/80 °C), thanh RAM + swap,
  GPU %/nhiệt (nếu có), mạng ↓/↑ và đĩa R/W (KB/s, M = MB/s), biểu đồ 60 s CPU % + nhiệt, hostname/uptime/load.
  Chạm màn (ngoài nút) → trang từng nhân (cột theo %), chạm lại để quay về. Không có dữ liệu > 3 s → "Waiting for PC".
- Vẫn bật `cyd_link`: `CYDPING` → `PONG sysmon`, `CYDBOOT`, `CYDLS`/`CYDPUT` dùng được khi đang chạy.
  Log heap mỗi 30 s ra UART0 + `/sd/sysmon/log/` (PC bỏ qua dòng log).
- Chạy trên PC (cần `pip install pyserial`, không cần psutil):
  ```sh
  scripts/sysmon-host.py                 # /dev/ttyUSB0, 1 s; board ở launcher → tự CYDRUN sysmon.bin
  scripts/sysmon-host.py -i 0.5 -v       # in dòng gửi đi
  scripts/sysmon-host.py --no-switch     # không tự chuyển app
  scripts/sysmon-host.py --once          # chỉ in một dòng số liệu (không cần board)
  ```
  Board ở launcher: thẻ chưa có `sysmon.bin` thì script đẩy `tools/sysmon/build/sysmon.bin` (`--bin` để đổi) rồi chạy;
  board ở tool khác có link → `CYDBOOT` trước. Mở cổng không kéo DTR/RTS; board reset/rút cáp → tự nối lại.
- Cảm biến: CPU `/proc/stat` (tổng + từng nhân), RAM/swap `/proc/meminfo`, `/proc/loadavg`, `/proc/uptime`,
  mạng `/proc/net/dev` (bỏ lo/docker/veth/br-/virbr/tun/tap), đĩa `/proc/diskstats` (đĩa vật lý, bỏ loop/dm/md/zram);
  nhiệt CPU hwmon `coretemp` "Package id 0", `k10temp`/`zenpower` "Tctl"/"Tdie", không có thì `/sys/class/thermal`
  (`x86_pkg_temp`...); GPU `nvidia-smi` (lỗi driver → thử lại mỗi 60 s), hoặc `amdgpu` (`gpu_busy_percent`, `temp1_input`, VRAM).

## Tool pomo — Pomodoro có mèo
- Làm việc → nghỉ ngắn, sau `So vong` lần thì nghỉ dài. Hết giờ: mèo nhảy, LED nháy, phát nhạc tới khi bấm OK / chạm mèo
  (tối đa 60 s; bật "Tu sang pha ke" thì tự chạy tiếp, tắt thì chờ). Bộ đếm dùng đồng hồ nội, không phụ thuộc Wi-Fi.
- **Loa**: cắm loa nhỏ 4–8 Ω vào cổng **SPEAK** của board (IO26 = DAC2, qua I2S0). Không bật DAC1: IO25 là CLK cảm ứng.
- **Nhạc**: 3 bài dựng sẵn, hoặc file WAV trong `/sd/pomo/*.wav` (PCM 8/16 bit, mono/stereo, 8–48 kHz, tên ≤ 31 ký tự, 12 file đầu).
  Đổi từ mp3: `ffmpeg -i bai.mp3 -ac 1 -ar 22050 -c:a pcm_s16le bai.wav`.
- **Wi-Fi** (⚙ → biểu tượng Wi-Fi): quét, chọn mạng 2.4 GHz, nhập mật khẩu. Chỉ bật Wi-Fi để lấy giờ rồi tắt; lấy lại mỗi 6 giờ,
  lỗi thì thử lại sau 5 phút. Mật khẩu lưu dạng thường trong NVS.
- Cài đặt lưu NVS `pomo`. Mặc định lần đầu lấy từ `config.json`:
  `{"pomo": {"work": 25, "short": 5, "long": 15, "rounds": 4, "volume": 6, "tune": 0, "wav": "", "auto": 1,
  "wifi_ssid": "", "wifi_pass": "", "tz": "<+07>-7", "ntp": "pool.ntp.org"}}` (`tz`, `ntp` luôn đọc từ file này).
- `pomo.c` (bộ đếm) và `tune.c` (sinh nhạc, đọc WAV) không phụ thuộc ESP-IDF, biên dịch test được trên PC.

## Build
Xem `AGENTS.md`.

## Chuyển tiếp về PC (comm, nút USB góc trên-phải)
Trạng thái nút được nhớ qua reset (mở cổng serial trên PC thường reset board). Khi bật, log ESP bị chặn.
- **UART**: cầu nối trong suốt PC ↔ thiết bị, mở `/dev/ttyUSB0` ở `pc_baud` (mặc định 115200, đặt trong `{"comm": {"pc_baud": 921600}}`).
- **CAN** (bus 1M chạy đầy cần ~180 KB/s, 115200 baud chỉ tải ~11 KB/s → tăng `pc_baud` hoặc lọc ID): slcan/Lawicel (S2–S8, O/L/C, t/T/r/R, V/F/N). Linux:
  ```
  sudo slcand -o -s6 -t hw -S 115200 /dev/ttyUSB0 can0 && sudo ip link set can0 up
  candump can0
  ```

## Đẩy firmware vào thẻ SD qua cáp USB (không rút thẻ)
Launcher nhận file qua USB-serial (UART0), ghi vào `/sd/fw/`, kiểm tra CRC32. Cần `pip install pyserial esptool`.
```
scripts/cyd-push.py tools/comm/build/comm.bin        # chép vào /sd/fw/comm.bin (~3.5 s ở 2 Mbaud mặc định)
scripts/cyd-push.py --run tools/comm/build/comm.bin  # chép rồi nạp + chạy (fw trùng SHA thì chạy luôn)
scripts/cyd-push.py --ls                             # liệt kê, * = đang nằm trong flash
```
Script dùng esptool xoá `otadata` để đưa board về launcher (`--no-reset` nếu đang ở launcher sẵn).
`-b 921600` nếu bộ chuyển USB-serial không chạy được 2 Mbaud.
Giao thức (dòng lệnh, xem `components/cyd_link/include/cyd_link.h`): `CYDPING`, `CYDBAUD`, `CYDLS`,
`CYDPUT <tên> <size> <crc32>`, `CYDRUN <tên>`, `CYDBOOT` (về launcher). Board in `CYDT ...` (đo thời gian) lên UART0.

## Tối ưu launcher (đo trên board thật, ESP32-2432S028R, SD 20 MHz)
| Chỉ số | Trước | Sau |
|---|---|---|
| `launcher.bin` | 463 904 B | 357 552 B (−23 %) |
| bootloader | 25 648 B | 23 568 B |
| Flash .text + .rodata | 327 183 + 75 232 B | 226 411 + 66 712 B |
| Heap trống lúc UI sẵn sàng (khối lớn nhất) | 173 532 B (110 592) | 170 440 B (110 592) |
| Thời gian tới `CYDL READY` (esp_timer, từ lúc app chạy) | 657 ms | 219 ms |
| Reset (RTS) → `CYDL READY` đo phía PC | 1.086 s | 0.407 s |
| Nạp `comm.bin` (492 KB) SD → ota_0 | 5 162 ms | 3 601 ms (xoá 1 469 ms, chờ SD 29 ms) |
| `cyd-push.py` | 6.87 s, 70 KB/s @921600 | 6.2 s, 77 KB/s @921600; **3.5 s, 136 KB/s @2 Mbaud** |

Đã làm:
- `launcher/sdkconfig.defaults`: tắt widget/tính năng LVGL không dùng, tắt assert LVGL, bỏ font 12,
  `NEWLIB_NANO_FORMAT` (code tránh `%lld`/`%f`), log mặc định + bootloader = WARN (bớt in log 115200 lúc boot).
  Giữ `ESP_ERR_TO_NAME_LOOKUP` (lỗi đọc được trên màn, vài KB).
- Màn reset (SWRESET 120 ms) chạy song song với mount SD; SLPOUT chỉ chờ 10 ms (datasheet: 5 ms).
- SHA256 ota_0 (~150 ms, đọc flash) tính ở task nền sau khi UI hiện, cập nhật dấu ✓; sau khi nạp lấy luôn SHA
  của file (esp_ota_end đã kiểm). `CYDLS`/`CYDRUN` chờ SHA xong nên kết quả không đổi.
- Nạp flash: task đọc SD (`read()` thẳng vào khối 16 KB, bỏ buffer 128 B của `FILE`) song song với ghi flash.
- CRC32: dùng `esp_rom_crc32_le` sau khi tự kiểm khớp `zlib.crc32(b"123456789") = 0xCBF43926` (cả nối tiếp),
  không khớp thì dùng bảng. `CYDPUT` trả `A` ngay khi đủ khối rồi mới ghi thẻ (PC gửi khối sau trong lúc ghi).
- UART0 ISR trong IRAM (`CONFIG_UART_ISR_IN_IRAM`): trước đó đọc flash (tính SHA) lúc đang nhận ở 921600 làm tràn FIFO, mất khối.

Không làm (và lý do):
- `BOOTLOADER_SKIP_VALIDATE_ON_POWER_ON`: ota_0 hỏng sẽ không còn rơi về factory mà crash lặp (tool chưa chạy
  tới chỗ đếm crash/giữ BOOT) — đổi ~vài chục ms lấy mất đường cứu hộ, không đáng.
- SD 40 MHz: sau khi đọc song song, chờ SD chỉ còn 29 ms/3.6 s, nhận file thì bị giới hạn bởi UART → không có lợi đo được.
- Đổi kích thước buffer vẽ LVGL / `LV_MEM`: RAM của launcher còn dư (>160 KB heap), không phải điểm nghẽn.

## App Android CYD Nav (`android/`)
Điện thoại làm phần nặng (GPS, tìm địa điểm Nominatim, lộ trình OSRM, đường OSM từ Overpass, đổi ra toạ độ dm, rút gọn)
rồi gửi qua BLE cho tool `tools/nav` vẽ — giao thức ở `docs/nav-protocol.md`.
Build: `/mnt/workspace/datphan/project/_docker/build.sh cyd-nav` → `_out/cyd-nav/app-debug-latest.apk`. Chi tiết: `android/AGENTS.md`.
Dữ liệu bản đồ © OpenStreetMap contributors.
