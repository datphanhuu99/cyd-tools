#!/usr/bin/env python3
"""Gửi thông số máy Linux này lên CYD (tool sysmon) qua cáp USB.

    sysmon-host.py                      # /dev/ttyUSB0, mỗi 1 s
    sysmon-host.py -p /dev/ttyUSB1 -i 0.5
    sysmon-host.py --no-switch          # không tự chuyển board sang sysmon
    sysmon-host.py --once               # in một dòng CYDSYS ra stdout rồi thoát (không cần board)

Cần: pip install pyserial (psutil không cần: đọc /proc, /sys, nvidia-smi).
Board đang ở launcher -> CYDRUN sysmon.bin (chưa có trên thẻ thì đẩy --bin lên);
đang chạy tool khác -> để yên (--force-switch: CYDBOOT rồi như trên). Chỉ tự chuyển MỘT lần khi vừa mở cổng (cắm cáp):
board rời sysmon sau đó (về menu launcher, reset) thì chỉ chờ, người dùng tự mở lại sysmon mới gửi tiếp.
Giao thức: docs/sysmon-protocol.md
"""

import argparse
import glob
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import zlib

import serial

BLK = 4096
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_BIN = os.path.join(HERE, "..", "tools", "sysmon", "build", "sysmon.bin")
VIRTUAL_NET = ("lo", "docker", "veth", "br-", "virbr", "vnet", "tun", "tap")


def read(path, default=None):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


# ---------------- số liệu ----------------
class Stats:
    def __init__(self):
        self.prev_cpu = None
        self.prev_io = None
        self.temp_path = find_cpu_temp()
        self.amd = find_amdgpu()
        self.nvsmi = shutil.which("nvidia-smi")
        self.nv_retry = 0.0

    def cpu(self):
        rows = {}
        for line in read("/proc/stat", "").splitlines():
            if line.startswith("cpu"):
                p = line.split()
                v = [int(x) for x in p[1:]]
                idle = v[3] + (v[4] if len(v) > 4 else 0)
                rows[p[0]] = (sum(v[:8]), idle)
        prev, self.prev_cpu = self.prev_cpu, rows
        if not prev:
            return None, []

        def pct(k):
            t, i = rows[k]
            pt, pi = prev.get(k, (t, i))
            dt = t - pt
            return round(100.0 * (dt - (i - pi)) / dt, 1) if dt > 0 else 0.0

        cores = sorted((k for k in rows if k != "cpu"), key=lambda k: int(k[3:]))
        return pct("cpu"), [round(pct(k)) for k in cores]

    def io(self):
        rx = tx = 0
        for line in read("/proc/net/dev", "").splitlines()[2:]:
            name, data = line.split(":", 1)
            if name.strip().startswith(VIRTUAL_NET):
                continue
            f = data.split()
            rx += int(f[0])
            tx += int(f[8])
        rd = wr = 0
        disks = {d for d in os.listdir("/sys/block") if not d.startswith(("loop", "ram", "zram", "dm-", "md", "sr"))}
        for line in read("/proc/diskstats", "").splitlines():
            f = line.split()
            if len(f) > 9 and f[2] in disks:
                rd += int(f[5]) * 512
                wr += int(f[9]) * 512
        now = time.monotonic()
        prev, self.prev_io = self.prev_io, (now, rx, tx, rd, wr)
        if not prev:
            return None, None
        dt = now - prev[0]
        k = [max(0, (a - b) / 1024 / dt) for a, b in zip(self.prev_io[1:], prev[1:])]
        return [round(k[0], 1), round(k[1], 1)], [round(k[2], 1), round(k[3], 1)]

    def gpu(self):
        if self.nvsmi and time.monotonic() >= self.nv_retry:
            try:
                out = subprocess.run(
                    [
                        self.nvsmi,
                        "--query-gpu=utilization.gpu,temperature.gpu,memory.used,memory.total",
                        "--format=csv,noheader,nounits",
                    ],
                    capture_output=True,
                    text=True,
                    timeout=2,
                    check=False,
                )
                if out.returncode == 0:
                    u, t, mu, mt = (float(x) for x in out.stdout.splitlines()[0].split(","))
                    return {"util": u, "temp": t, "mem": [mu, mt]}
            except (OSError, subprocess.SubprocessError, ValueError, IndexError):
                pass
            self.nv_retry = time.monotonic() + 60  # driver không chạy: thử lại sau 1 phút
        if self.amd:
            hw, dev = self.amd
            g = {}
            u = read(os.path.join(dev, "gpu_busy_percent"))
            t = read(os.path.join(hw, "temp1_input"))
            mu = read(os.path.join(dev, "mem_info_vram_used"))
            mt = read(os.path.join(dev, "mem_info_vram_total"))
            if u:
                g["util"] = float(u)
            if t:
                g["temp"] = int(t) / 1000
            if mu and mt:
                g["mem"] = [int(mu) >> 20, int(mt) >> 20]
            return g or None
        for card in sorted(glob.glob("/sys/class/drm/card*/gt_cur_freq_mhz")):  # Intel iGPU: % = xung hiện tại / tối đa
            cur, mx = read(card), read(card.replace("gt_cur", "gt_RP0"))
            if cur and mx and int(mx):
                return {"util": round(int(cur) * 100 / int(mx))}
        return None

    def sample(self):
        d: dict[str, object] = {"host": socket.gethostname()}
        cpu, cores = self.cpu()
        if cpu is not None:
            d["cpu"], d["cores"] = cpu, cores
        if self.temp_path:
            t = read(self.temp_path)
            if t:
                d["temp"] = round(int(t) / 1000, 1)
        mi = {}
        for line in read("/proc/meminfo", "").splitlines():
            k, v = line.split(":", 1)
            mi[k] = int(v.split()[0]) // 1024  # MB
        if "MemTotal" in mi:
            d["ram"] = [mi["MemTotal"] - mi.get("MemAvailable", mi.get("MemFree", 0)), mi["MemTotal"]]
        if mi.get("SwapTotal"):
            d["swap"] = [mi["SwapTotal"] - mi.get("SwapFree", 0), mi["SwapTotal"]]
        g = self.gpu()
        if g:
            d["gpu"] = g
        net, disk = self.io()
        if net:
            d["net"], d["disk"] = net, disk
        la = read("/proc/loadavg")
        if la:
            d["load"] = [float(x) for x in la.split()[:3]]
        fans = []
        for f in sorted(glob.glob("/sys/class/hwmon/hwmon*/fan*_input")):
            v = read(f)
            if v and v.isdigit():
                fans.append(int(v))
        for line in read("/proc/acpi/ibm/fan", "").splitlines():  # ThinkPad
            if line.startswith("speed:"):
                fans.append(int(line.split()[1]))
        if fans:
            d["fans"] = fans[:4]
        try:
            vfs = os.statvfs("/")
            tot = vfs.f_blocks * vfs.f_frsize
            d["fs"] = [round((tot - vfs.f_bfree * vfs.f_frsize) / 2**30, 1), round(tot / 2**30, 1)]
        except OSError:
            pass
        up = read("/proc/uptime")
        if up:
            d["up"] = int(float(up.split()[0]))
        return d


def find_cpu_temp():
    """Đường dẫn temp*_input của nhiệt độ gói CPU (hwmon), không có thì thermal_zone."""
    prefer = {"coretemp": ("Package id 0",), "k10temp": ("Tctl", "Tdie"), "zenpower": ("Tctl", "Tdie")}
    for hw in sorted(glob.glob("/sys/class/hwmon/hwmon*")):
        labels = prefer.get(read(os.path.join(hw, "name"), ""))
        if labels is None:
            continue
        inputs = sorted(glob.glob(os.path.join(hw, "temp*_input")))
        for want in labels:
            for inp in inputs:
                if read(inp.replace("_input", "_label"), "") == want:
                    return inp
        if inputs:
            return inputs[0]
    zones = sorted(glob.glob("/sys/class/thermal/thermal_zone*"))
    for z in zones:
        if read(os.path.join(z, "type"), "") in ("x86_pkg_temp", "cpu-thermal", "cpu_thermal", "soc_thermal"):
            return os.path.join(z, "temp")
    return os.path.join(zones[0], "temp") if zones else None


def find_amdgpu():
    for hw in glob.glob("/sys/class/hwmon/hwmon*"):
        if read(os.path.join(hw, "name")) == "amdgpu":
            dev = os.path.realpath(os.path.join(hw, "device"))
            if os.path.exists(os.path.join(dev, "gpu_busy_percent")):
                return hw, dev
    return None


def describe_sensors(st):
    print("CPU temp:", st.temp_path or "không có")
    print("GPU:", "amdgpu " + st.amd[1] if st.amd else ("nvidia-smi" if st.nvsmi else "không có"))


# ---------------- serial ----------------
class Link:
    def __init__(self, port):
        self.port = port
        self.s = None
        self.rx = bytearray()

    def open(self):
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = self.port, 115200, 0.1
        s.dtr = s.rts = True  # cả hai cùng bật: không reset board khi mở (False thì CH340 reset board mỗi lần mở)
        s.open()
        self.s, self.rx = s, bytearray()

    def close(self):
        if self.s:
            try:
                self.s.close()
            except OSError:
                pass
        self.s = None

    def write(self, b):
        self.s.write(b)

    def lines(self, timeout):
        """Sinh các dòng nhận được trong `timeout` giây (log ESP cũng có, bên gọi tự lọc)."""
        end = time.monotonic() + timeout
        while True:
            while b"\n" in self.rx:
                i = self.rx.index(b"\n")
                line = bytes(self.rx[:i]).strip().decode(errors="replace")
                del self.rx[: i + 1]
                if line:
                    yield line
            if time.monotonic() >= end:
                return
            self.rx.extend(self.s.read(self.s.in_waiting or 1))

    def wait(self, words, timeout):
        for line in self.lines(timeout):
            if any(line == w or line.startswith(w + " ") for w in words):
                return line
        return None

    def ping(self, timeout):
        """-> None | "" (launcher) | tên app"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self.s.reset_input_buffer()
            self.rx.clear()
            self.write(b"\nCYDPING\n")
            r = self.wait(["PONG"], 0.5)
            if r:
                return r[5:].split("\x1b")[0].strip()  # log ESP có thể dính cuối dòng
        return None

    def put(self, path, name):
        with open(path, "rb") as f:
            data = f.read()
        self.write(b"CYDPUT %s %d %d\n" % (name.encode(), len(data), zlib.crc32(data)))
        if self.wait(["OK", "ERR"], 5) != "OK":
            return False
        for i in range(0, len(data), BLK):
            self.write(data[i : i + BLK])
            if self.wait(["A", "ERR"], 5) != "A":
                return False
        return self.wait(["DONE", "ERR"], 10) == "DONE"


def ensure_sysmon(link, a):
    """Đưa board về trạng thái chạy sysmon. True nếu xong."""
    for _ in range(4):
        who = link.ping(15)
        if who is None:
            if not a.no_switch:
                print("Board không trả lời CYDPING (đang chạy tool không bật link? giữ BOOT để về launcher)")
            return False
        if who == "sysmon":
            return True
        if a.no_switch:
            msg = f"Board đang chạy {who or 'launcher'}, chờ người dùng mở sysmon"
            if msg != getattr(a, "_last", None):
                print(msg)
                a._last = msg
            return False
        if who and not a.force_switch:
            # không ngắt tool người dùng đang chạy (vd sau khi mất nguồn board tự vào lại tool cũ)
            a.no_switch = True
            print(f"Board đang chạy {who}, không ép sang sysmon (--force-switch để ép)")
            return False
        if who:
            print(f"Board đang chạy {who} -> CYDBOOT về launcher")
            link.write(b"CYDBOOT\n")
            link.wait(["OK"], 2)
            time.sleep(1)
            continue
        link.write(b"CYDLS\n")
        files = []
        while True:
            line = link.wait(["F", "END"], 3)
            if not line or line == "END":
                break
            files.append(line.split()[1])
        if "sysmon.bin" not in files:
            if not os.path.exists(a.bin):
                print(
                    f"Thẻ SD chưa có sysmon.bin và không thấy {a.bin}: chạy cyd-push.py tools/sysmon/build/sysmon.bin"
                )
                return False
            print(f"Đẩy {a.bin} lên thẻ ...")
            if not link.put(a.bin, "sysmon.bin"):
                print("Đẩy sysmon.bin thất bại")
                return False
        print("Launcher -> CYDRUN sysmon.bin")
        link.write(b"CYDRUN sysmon.bin\n")
        r = link.wait(["OK", "ERR"], 5)
        if not r or r.startswith("ERR"):
            print("CYDRUN lỗi:", r)
            return False
        time.sleep(2 if r == "OK loaded" else 8)  # "OK flash": launcher nạp ota_0 trước khi boot
    return False


def stream(link, st, a):
    n = 0
    start = time.monotonic()  # log khởi động còn sót ngay sau ping không phải reset mới
    while True:
        t0 = time.monotonic()
        line = "CYDSYS " + json.dumps(st.sample(), separators=(",", ":"))
        link.write(line.encode() + b"\n")
        if a.verbose:
            print(line)
        n += 1
        check = n % 5 == 0
        if check:
            link.write(b"CYDPING\n")
        ok = not check
        for rx in link.lines(max(0.05, a.interval - (time.monotonic() - t0))):
            if rx.startswith("PONG"):
                ok = rx[5:].split("\x1b")[0].strip() == "sysmon"
            elif (rx == "CYDL READY" or rx.startswith("rst:")) and time.monotonic() - start > 3:
                print("Board vừa khởi động lại")
                return
            elif a.verbose:
                print("  <", rx)
        if not ok:
            print("Board không còn trả lời như sysmon")
            return


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("-i", "--interval", type=float, default=1.0, help="giây giữa hai lần gửi")
    ap.add_argument("--no-switch", action="store_true", help="không tự chuyển board sang sysmon")
    ap.add_argument("--force-switch", action="store_true", help="đang chạy tool khác thì vẫn CYDBOOT rồi mở sysmon")
    ap.add_argument("--bin", default=DEFAULT_BIN, help="sysmon.bin để đẩy lên nếu thẻ chưa có")
    ap.add_argument("--once", action="store_true", help="in 1 dòng CYDSYS rồi thoát")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()

    st = Stats()
    st.sample()
    if a.once:
        time.sleep(1)
        print("CYDSYS " + json.dumps(st.sample(), separators=(",", ":")))
        return
    describe_sensors(st)
    link = Link(a.port)
    while True:
        try:
            link.open()
            if ensure_sysmon(link, a):
                print(f"Đang gửi lên {a.port} mỗi {a.interval:.1f} s (Ctrl+C để dừng)")
                a._last = None
                stream(link, st, a)
                a.no_switch = True  # board đã rời sysmon: không ép lại, để người dùng dùng menu
            elif a.no_switch:
                time.sleep(3)
        except (serial.SerialException, OSError) as e:
            print("Lỗi cổng:", e)
        except KeyboardInterrupt:
            link.close()
            return
        link.close()
        time.sleep(2)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
