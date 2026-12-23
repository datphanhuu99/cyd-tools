# Giao thức BLE CYD-Nav (v1)

App Android (central) ↔ tool `nav` trên CYD (peripheral). Điện thoại làm phần nặng
(GPS, lộ trình OSRM, đường OSM, đổi toạ độ ra mét, rút gọn); CYD chỉ vẽ.

## GATT
- Tên quảng bá: `CYD-Nav`
- Service: `6e9a0001-5c1d-4f2b-9a3e-7c0d1a2b3c4d`
- `RX` (điện thoại → CYD, Write Without Response): `6e9a0002-5c1d-4f2b-9a3e-7c0d1a2b3c4d`
- `TX` (CYD → điện thoại, Notify): `6e9a0003-5c1d-4f2b-9a3e-7c0d1a2b3c4d`
- Điện thoại xin MTU 247 sau khi kết nối, rồi bật notify TX (CCCD). CYD gửi HELLO ngay khi notify được bật
  (notify trước đó không tới được điện thoại).

## Đóng gói (cả 2 chiều)
Mỗi lần ghi / notify là một **gói**: `[seq u8][flags u8][payload...]`
- `flags` bit0 = gói đầu của bản tin, bit1 = gói cuối. Bản tin vừa 1 gói → flags = 3.
- `seq` tăng dần (quay vòng 255→0); CYD bỏ bản tin nếu seq nhảy cóc giữa chừng.
- Ghép payload các gói → **bản tin**: `[type u8][body...]`. Bản tin tối đa 4096 B.
- Mọi số nguyên **little-endian**.

## Hệ toạ độ
Toạ độ cục bộ theo mét quanh một **anchor** (điểm gốc, thường là vị trí lúc tải bản đồ):
`x` = Đông, `y` = Bắc, đơn vị **dm** (0,1 m), kiểu `int16` (±3276 m).
Điện thoại đổi lat/lon → (x, y) bằng phép chiếu equirectangular quanh anchor.
Khi người dùng đi xa anchor quá ~R/2 (R = vùng đã gửi), điện thoại gửi bản đồ mới với anchor mới.

## Bản tin điện thoại → CYD
| type | Tên | Body |
|---|---|---|
| 0x01 | MAP_BEGIN | `anchor u16`, `lat i32`, `lon i32` (×1e-7, chỉ để hiển thị) |
| 0x02 | WAY | `anchor u16`, `cls u8`, `n u8` (≤ 120), `n × (x i16, y i16)` |
| 0x03 | MAP_END | `anchor u16`, `ways u16` |
| 0x04 | ROUTE | `anchor u16`, `part u8`, `last u8`, `n u8`, `n × (x i16, y i16)` (lộ trình dài chia nhiều part, part 0 xoá lộ trình cũ) |
| 0x05 | POS | `anchor u16`, `x i16`, `y i16`, `heading u16` (0,1°, 0 = Bắc, theo chiều kim đồng hồ), `speed u16` (cm/s), `acc u8` (m) |
| 0x06 | MANEUVER | `kind u8`, `dist u16` (m tới điểm rẽ), `remain u32` (m còn lại), `eta u16` (giây), `name` UTF-8 tới hết bản tin (app bỏ dấu tiếng Việt → ASCII) |
| 0x07 | CLEAR_ROUTE | (rỗng) – kết thúc dẫn đường |

Bản tin có `anchor` khác anchor hiện tại của bản đồ đang hiển thị → CYD giữ bản đồ cũ tới khi nhận đủ MAP_BEGIN…MAP_END mới rồi mới đổi (không nháy).

`cls` (lớp đường, quyết định độ dày/màu):
0 motorway/trunk · 1 primary · 2 secondary · 3 tertiary · 4 residential/unclassified/living_street · 5 service/track · 6 footway/path/cycleway/steps.

`kind` (MANEUVER): 0 đi thẳng · 1 chếch trái · 2 rẽ trái · 3 rẽ gắt trái · 4 chếch phải · 5 rẽ phải · 6 rẽ gắt phải · 7 quay đầu · 8 vòng xuyến · 9 nhập làn/đường · 10 tới nơi · 11 xuất phát.

## Bản tin CYD → điện thoại
| type | Tên | Body |
|---|---|---|
| 0x81 | HELLO | `proto u8` (=1), `w u16`, `h u16`, `zoom u16` (m) |
| 0x82 | ZOOM | `zoom u16` (m: 100/200/500) – điện thoại gửi vùng bản đồ bán kính ≥ 2 × zoom |
| 0x83 | ACK_MAP | `anchor u16` – CYD đã nhận đủ bản đồ |

## Giới hạn
- CYD giữ tối đa ~6000 điểm đường (pool 8000 điểm / 1500 way: bản cũ + mới ≤ 8000 thì đổi không nháy) + 2000 điểm lộ trình; điện thoại rút gọn (Douglas-Peucker ~1–2 m) và ưu tiên lớp đường lớn nếu vượt.
- POS 1–5 Hz.
