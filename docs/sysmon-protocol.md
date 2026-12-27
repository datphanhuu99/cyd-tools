# Giao thức sysmon (PC → CYD qua USB-serial)

Cổng: CH340 trên CYD ↔ UART0 ESP32, 115200 8N1 (có thể đổi bằng `CYDBAUD`, nhưng 115200 dư cho ~1 dòng/s).
Mở cổng với DTR = RTS = True (cả hai bật = mạch auto-reset không kéo EN/IO0; False làm board reset khi mở). Board có thể vẫn reset khi mở: chờ `CYDPING` trả lời (≤ 15 s).

## Nhận diện / điều khiển (của `cyd_link`, chung với launcher và `scripts/cyd-push.py`)
| PC gửi | CYD trả |
|---|---|
| `CYDPING` | `PONG sysmon` (launcher: `PONG`; tool khác: `PONG <tên>` nếu có đặt `id`) |
| `CYDBOOT` | `OK`, rồi về launcher |
| `CYDLS`, `CYDPUT`, `CYDBAUD` | như launcher (xem `components/cyd_link/include/cyd_link.h`) |
| `CYDRUN x.bin` | trong sysmon: `ERR not launcher` |

Luồng của `scripts/sysmon-host.py`: ping → `PONG sysmon`: gửi số liệu; `PONG` (launcher): `CYDLS`, thiếu
`sysmon.bin` thì `CYDPUT`, rồi `CYDRUN sysmon.bin` và ping lại; `PONG <khác>`: để yên tool đó (chỉ với `--force-switch` mới `CYDBOOT` rồi như launcher).
Khi đang gửi: cứ 5 dòng thì ping một lần; không thấy `PONG sysmon`, hoặc thấy `CYDL READY` / `rst:` (board vừa
khởi động lại) → chỉ ping chờ: việc tự chuyển sang sysmon chỉ làm một lần khi vừa mở cổng (cắm cáp), để người dùng
về menu launcher được; họ mở lại sysmon trên màn thì host gửi tiếp.

## Dòng số liệu
Một dòng mỗi chu kỳ (mặc định 1 s), kết thúc `\n`, tối đa 1023 byte (dài hơn bị cắt → JSON lỗi → bỏ):
```
CYDSYS {"host":"datphan","cpu":3.3,"cores":[3,5,4,2],"temp":38.0,"ram":[10318,15812],"swap":[7043,25871],
        "gpu":{"util":12,"temp":45,"mem":[512,4096]},"net":[9.5,3.8],"disk":[0,119.7],"load":[2.69,1.8,1.0],"up":748303}
```
(trên dây là một dòng, không có khoảng trắng). **Mọi trường đều tuỳ chọn**; thiếu thì CYD hiện `--` hoặc ẩn hàng.

| Khoá | Kiểu | Ý nghĩa |
|---|---|---|
| `cpu` | số | CPU tổng, % (0–100) |
| `cores` | mảng số | % từng nhân (tối đa 32 được vẽ) |
| `temp` | số | nhiệt CPU (gói), °C |
| `ram` | [used, total] | MB; used = MemTotal − MemAvailable |
| `swap` | [used, total] | MB; vắng hoặc total = 0 → ẩn |
| `gpu` | object | `util` %, `temp` °C, `mem` [used, total] MB — từng khoá tuỳ chọn; vắng `gpu` → ẩn hàng GPU |
| `net` | [rx, tx] | KB/s (1 KB = 1024 B), tổng các card vật lý |
| `disk` | [read, write] | KB/s, tổng các đĩa vật lý |
| `load` | [1, 5, 15] | load average |
| `host` | chuỗi | hostname (hiện tối đa 31 ký tự) |
| `up` | số nguyên | uptime, giây |

CYD không trả lời từng dòng (tránh làm nghẽn). Log ESP (`I (...) sysmon: ...`) có thể xen vào chiều CYD → PC;
PC chỉ quan tâm `PONG`, `OK`, `ERR`, `F`, `END`, `A`, `DONE`, `CYDL READY`, `rst:`.

## Chạy nền bằng systemd --user (ví dụ, không tự cài)
`~/.config/systemd/user/cyd-sysmon.service`:
```ini
[Unit]
Description=CYD sysmon host

[Service]
ExecStart=/usr/bin/python3 %h/path/to/cyd-tools/scripts/sysmon-host.py -p /dev/ttyUSB0
Restart=always
RestartSec=5

[Install]
WantedBy=default.target
```
`systemctl --user daemon-reload && systemctl --user enable --now cyd-sysmon` (user phải thuộc nhóm `dialout`).
Script tự nối lại khi rút cáp; nếu cổng biến mất hẳn, systemd khởi động lại sau 5 s.

## Trường thêm (v1.1)
| `fans` | mảng số | tốc độ quạt, rpm (hwmon `fan*_input`, ThinkPad `/proc/acpi/ibm/fan`), tối đa 4 |
| `fs` | [used, total] | dung lượng ổ `/`, GB |
Hiện ở trang 2 (chạm màn hình), cùng VRAM GPU.

## Tự chạy khi cắm (khuyên dùng)
`scripts/install-sysmon.sh` cài một lần (cần sudo): udev rule cho CH340 1a86:7523 + `cyd-sysmon@.service`
(systemd --user). Cắm CYD → service tự bật; rút → tự dừng. Gỡ: `--remove`.
