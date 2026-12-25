#!/usr/bin/env python3
"""Đẩy firmware .bin vào thẻ SD của CYD qua cáp USB (không cần rút thẻ).

    cyd-push.py tools/comm/build/comm.bin          # chép vào /sd/fw/comm.bin
    cyd-push.py --run tools/comm/build/comm.bin    # chép rồi nạp + chạy luôn
    cyd-push.py --ls                               # liệt kê /sd/fw (* = đang nằm trong flash)

Cần: pip install pyserial esptool
Các bước: esptool xoá otadata (board về launcher) -> nói chuyện với launcher qua serial.
Dùng --no-reset nếu board đang ở launcher sẵn.
"""
import argparse
import os
import shutil
import subprocess
import sys
import time
import zlib

import serial

BLK = 4096


def to_launcher(port):
    """Xoá otadata -> bootloader chạy factory (launcher). esptool tự reset sau khi xong."""
    args = ["-p", port, "--after", "hard_reset", "erase_region", "0xd000", "0x2000"]
    try:
        import esptool  # noqa: F401
        cmd = [sys.executable, "-m", "esptool"] + args
    except ImportError:
        exe = shutil.which("esptool.py") or shutil.which("esptool")
        if not exe:
            sys.exit("Thiếu esptool (pip install esptool), hoặc dùng --no-reset khi board đang ở launcher")
        cmd = [exe] + args
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.exit("esptool lỗi:\n" + r.stdout)


def open_port(port):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.dtr = s.rts = True  # cả hai cùng bật = mạch auto-reset không kéo EN/IO0; False lại làm board reset khi mở
    s.open()
    return s


_rx = bytearray()  # dữ liệu đọc thừa, giữ lại cho lần gọi sau


def wait_for(s, words, timeout):
    """Đọc từng dòng tới khi gặp dòng bắt đầu bằng một trong các từ khoá; bỏ qua log ESP."""
    end = time.time() + timeout
    while True:
        while b"\n" in _rx:
            i = _rx.index(b"\n")
            line = bytes(_rx[:i]).strip().decode(errors="replace")
            del _rx[: i + 1]
            for w in words:
                if line == w or line.startswith(w + " ") or (w.endswith(" ") and line.startswith(w)):
                    return line
        if time.time() >= end:
            return None
        _rx.extend(s.read(s.in_waiting or 1))  # không chờ đủ N byte -> không dính timeout


def ping(s, timeout=12):
    end = time.time() + timeout
    while time.time() < end:
        s.reset_input_buffer()
        _rx.clear()
        s.write(b"\nCYDPING\n")
        if wait_for(s, ["PONG"], 0.4):
            return True
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", nargs="?")
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=2000000,
                    help="baud khi truyền (CH340 trên CYD chạy ổn 2000000; lỗi thì thử 921600)")
    ap.add_argument("-n", "--name", help="tên trên thẻ (mặc định = tên file)")
    ap.add_argument("--run", action="store_true", help="nạp vào flash và chạy sau khi chép")
    ap.add_argument("--ls", action="store_true", help="liệt kê /sd/fw")
    ap.add_argument("--no-reset", action="store_true", help="board đang ở launcher, không cần esptool")
    a = ap.parse_args()
    if not a.ls and not a.file:
        ap.error("cần file .bin hoặc --ls")

    if not a.no_reset:
        print("→ đưa board về launcher ...")
        to_launcher(a.port)
    s = open_port(a.port)
    if not ping(s):
        sys.exit("Không thấy launcher trả lời (CYDPING).")
    if a.baud != 115200:
        s.write(b"CYDBAUD %d\n" % a.baud)
        if not wait_for(s, ["OK"], 2):
            sys.exit("Đổi baud thất bại")
        time.sleep(0.05)
        s.baudrate = a.baud
        if not ping(s, 3):
            sys.exit("Mất kết nối sau khi đổi baud (thử -b 921600)")

    if a.ls:
        s.write(b"CYDLS\n")
        while True:
            line = wait_for(s, ["F ", "END"], 3)
            if not line or line == "END":
                break
            print(line[2:])
        return

    data = open(a.file, "rb").read()
    if not data or data[0] != 0xE9:
        sys.exit("Không phải image ESP32")
    name = a.name or os.path.basename(a.file)
    s.write(b"CYDPUT %s %d %d\n" % (name.encode(), len(data), zlib.crc32(data)))
    r = wait_for(s, ["OK", "ERR"], 5)
    if r != "OK":
        sys.exit("Launcher từ chối: %s" % r)
    t0 = time.time()
    for i in range(0, len(data), BLK):
        s.write(data[i:i + BLK])
        r = wait_for(s, ["A", "ERR"], 5)
        if r != "A":
            sys.exit("\nLỗi khi gửi: %s" % r)
        done = min(i + BLK, len(data))
        if sys.stdout.isatty() or done == len(data):
            print("\r  %s: %3d%%  %d/%d B" % (name, done * 100 // len(data), done, len(data)), end="", flush=True)
    r = wait_for(s, ["DONE", "ERR"], 10)
    dt = time.time() - t0
    print("\n%s (%.1f s, %.0f KB/s)" % (r, dt, len(data) / 1024 / dt))
    if r != "DONE":
        sys.exit(1)
    if a.run:
        s.write(b"CYDRUN %s\n" % name.encode())
        r = wait_for(s, ["OK", "ERR"], 5)
        print("run:", r)


if __name__ == "__main__":
    main()
