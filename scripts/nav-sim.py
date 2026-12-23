#!/usr/bin/env python3
"""Giả lập điện thoại cho tool nav (docs/nav-protocol.md) qua BLE — test CYD không cần app Android.

    pip install bleak
    scripts/nav-sim.py                 # tìm "CYD-Nav", gửi cảnh giả lập, lặp mãi
    scripts/nav-sim.py --laps 1 -v     # 1 vòng, in mọi bản tin CYD gửi về
    scripts/nav-sim.py --addr 14:33:5C:0A:45:62

Cảnh (giống chế độ NAV_DEMO trong firmware): lưới phố mỗi 100 m trong ±1 km (đường lớn mỗi 500 m),
vài lối đi chéo, lộ trình chữ L (Nam -> Bắc theo x=0 rồi rẽ phải sang Đông theo y=300 m),
vị trí chạy 12 m/s gửi POS 5 Hz, MANEUVER 1 Hz. Mỗi vòng gửi lại bản đồ với anchor khác (1 <-> 2)
để thử đổi bản đồ không nháy. In HELLO / ZOOM / ACK_MAP từ CYD.
"""
import argparse
import asyncio
import math
import struct
import sys

from bleak import BleakClient, BleakScanner

RX = "6e9a0002-5c1d-4f2b-9a3e-7c0d1a2b3c4d"
TX = "6e9a0003-5c1d-4f2b-9a3e-7c0d1a2b3c4d"
ROUTE = [(0, -800), (0, 300), (700, 300)]  # m
V = 12.0  # m/s
LAT, LON = 107769000, 1067009000  # ×1e-7


class Link:
    def __init__(self, client, chunk):
        self.c, self.chunk, self.seq = client, chunk, 0

    async def send(self, msg):
        """Bản tin -> gói [seq][flags][payload] (bit0 đầu, bit1 cuối), ghi không phản hồi."""
        n, off = len(msg), 0
        while True:
            part = msg[off:off + self.chunk]
            fl = (1 if off == 0 else 0) | (2 if off + len(part) >= n else 0)
            await self.c.write_gatt_char(RX, bytes([self.seq, fl]) + part, response=False)
            self.seq = (self.seq + 1) & 0xFF
            off += len(part)
            if off >= n:
                return


def map_msgs(anchor, step, half):
    out = [struct.pack("<BHii", 0x01, anchor, LAT, LON)]
    k = half // step
    for d in range(2):
        for i in range(-k, k + 1):
            m = i * step
            cls = (1 if m == 0 else 2) if m % 500 == 0 else (4 if i % 2 else 3)
            line = [(j * step * 10, m * 10) if d else (m * 10, j * step * 10) for j in range(-k, k + 1)]
            for o in range(0, len(line) - 1, 119):  # WAY tối đa 120 điểm
                seg = line[o:o + 120]
                out.append(struct.pack("<BHBB", 0x02, anchor, cls, len(seg))
                           + b"".join(struct.pack("<hh", *p) for p in seg))
    for i in range(-4, 5):
        out.append(struct.pack("<BHBBhhhh", 0x02, anchor, 6 if i & 1 else 5, 2,
                               i * 2000 - 500, -500, i * 2000 + 500, 500))
    out.append(struct.pack("<BHH", 0x03, anchor, len(out) - 1))
    pts = b"".join(struct.pack("<hh", int(x * 10), int(y * 10)) for x, y in ROUTE)
    out.append(struct.pack("<BHBBB", 0x04, anchor, 0, 1, len(ROUTE)) + pts)
    return out


def on_notify(verbose):
    def cb(_h, data):
        if len(data) < 3:
            return
        t, b = data[2], bytes(data[3:])
        if t == 0x81:
            proto, w, h, z = struct.unpack("<BHHH", b[:7])
            print(f"<- HELLO proto={proto} {w}x{h} zoom={z} m")
        elif t == 0x82:
            print(f"<- ZOOM {struct.unpack('<H', b[:2])[0]} m")
        elif t == 0x83:
            print(f"<- ACK_MAP anchor={struct.unpack('<H', b[:2])[0]}")
        elif verbose:
            print(f"<- ? {data.hex()}")
    return cb


async def main():
    sys.stdout.reconfigure(line_buffering=True)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--addr", help="địa chỉ BLE (mặc định: tìm theo tên)")
    ap.add_argument("--name", default="CYD-Nav")
    ap.add_argument("--laps", type=int, default=0, help="số vòng (0 = mãi)")
    ap.add_argument("--grid", type=int, default=100, help="khoảng cách phố (m), mặc định 100")
    ap.add_argument("--half", type=int, default=1000, help="nửa cạnh lưới (m), mặc định 1000; "
                    "--grid 50 --half 1350 ~ 6000 điểm (thử giới hạn)")
    ap.add_argument("--chunk", type=int, default=0, help="payload mỗi gói (mặc định theo MTU; BlueZ hay báo 23 -> 18 B, ép --chunk 242 nếu CYD log mtu 247)")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()

    addr = a.addr
    if not addr:
        print(f"scanning for {a.name} ...")
        dev = await BleakScanner.find_device_by_name(a.name, timeout=15)
        if not dev:
            sys.exit(f"không thấy {a.name}")
        addr = dev.address
    async with BleakClient(addr) as c:
        if hasattr(c, "_acquire_mtu"):  # BlueZ: phải hỏi MTU thật, không thì mtu_size = 23
            try:
                await c._acquire_mtu()
            except Exception:
                pass
        mtu = c.mtu_size or 23
        if a.chunk:
            chunk = a.chunk
        else:
            chunk = max(20, min(mtu, 247) - 3) - 2
        print(f"connected {addr}, mtu {mtu}, chunk {chunk} B")
        await c.start_notify(TX, on_notify(a.verbose))
        link = Link(c, chunk)
        seg = [math.dist(ROUTE[i], ROUTE[i + 1]) for i in range(len(ROUTE) - 1)]
        total = sum(seg)
        anchor, hd, lap = 1, 0.0, 0
        while a.laps == 0 or lap < a.laps:
            msgs = map_msgs(anchor, a.grid, a.half)
            for m in msgs:
                await link.send(m)
            npts = sum(m[4] for m in msgs if m[0] == 0x02)
            print(f"-> map anchor {anchor}: {len(msgs) - 3} ways, {npts} pts + route")
            s, k = 0.0, 0
            while s <= total:
                i, acc = 0, 0.0
                while i < len(seg) - 1 and s > acc + seg[i]:
                    acc += seg[i]
                    i += 1
                u = (s - acc) / seg[i]
                (x0, y0), (x1, y1) = ROUTE[i], ROUTE[i + 1]
                x, y = x0 + (x1 - x0) * u, y0 + (y1 - y0) * u
                want = math.degrees(math.atan2(x1 - x0, y1 - y0))
                d = (want - hd + 540) % 360 - 180
                hd = (hd + max(-15, min(15, d))) % 360
                await link.send(struct.pack("<BHhhHHB", 0x05, anchor, int(x * 10), int(y * 10),
                                            int(hd * 10), int(V * 100), 5))
                if k % 5 == 0:
                    before = s < seg[0]
                    name = b"Nguyen Hue" if before else b"Le Loi"
                    dist = (seg[0] - s) if before else (total - s)
                    await link.send(struct.pack("<BBHIH", 0x06, 5 if before else 10, int(dist),
                                                int(total - s), int((total - s) / V)) + name)
                await asyncio.sleep(0.2)
                s += V * 0.2
                k += 1
            anchor = 2 if anchor == 1 else 1
            lap += 1
        await link.send(bytes([0x07]))  # CLEAR_ROUTE
        print("done")


if __name__ == "__main__":
    asyncio.run(main())
