# AGENTS.md — CYD Nav (android/)

App Android điều khiển tool `nav` trên CYD qua BLE. Hợp đồng: `../docs/nav-protocol.md` (sửa giao thức → sửa cả firmware `tools/nav`).

Stack: Kotlin, Compose + Material 3, AGP 9.2.1 (Kotlin tích hợp), Gradle 9.4.1, JVM 17, minSdk 24, compile/targetSdk 37.
Phụ thuộc runtime: chỉ AndroidX (core, activity-compose, lifecycle, compose). HTTP = HttpURLConnection, JSON = org.json, vị trí = LocationManager (không Play Services), lưu = SharedPreferences.

## Build / test
`/mnt/workspace/datphan/project/_docker/build.sh cyd-nav` → spotlessCheck (ktlint) + testDebugUnitTest + assembleDebug → `_out/cyd-nav/`.
Format file đã sửa: `build.sh cyd-nav spotlessApply`.

## Cấu trúc (`app/src/main/java/com/datphan/cydnav/`)
- `core/ble`: `Protocol` (UUID, bản tin LE), `Framing` (seq/flags), `BleLink` (quét, MTU 247, notify, hàng đợi ghi có chờ ack, tự kết nối lại).
- `core/geo` (chiếu equirectangular, Douglas-Peucker, polyline6, cắt theo bán kính), `core/text` (bỏ dấu), `core/net` (HTTP + User-Agent).
- `feature/search` (Nominatim ≤1 req/s, cache), `feature/route` (OSRM, kind, RouteTracker, lệch tuyến), `feature/map` (Overpass, SceneBuilder: ngân sách điểm, chia khúc ≤120).
- `nav`: `NavService` (foreground location|connectedDevice, GPS 2 Hz) → `NavEngine` (điều phối) → `NavHub` (StateFlow cho UI), `Settings`.
- `ui`: Activity (xin quyền), ViewModel, MainScreen, ScenePreview (vẽ đúng cảnh gửi CYD), Theme (seed #3E7F8C).

## Lệch chuẩn
- Không Koin: chỉ một service + một object `NavHub`, DI thủ công đủ dùng.
- Unit test JVM thuần (không Robolectric): logic không phụ thuộc Android; `org.json:json` chỉ ở testImplementation.
