#!/bin/sh
# Cài một lần: từ đó cắm CYD (CH340 1a86:7523) vào là tự hiện thông số máy, không cần chạy tay.
#   scripts/install-sysmon.sh            # cài
#   scripts/install-sysmon.sh --remove   # gỡ
set -e
DIR=$(cd "$(dirname "$0")/.." && pwd)
UNIT="$HOME/.config/systemd/user/cyd-sysmon@.service"
RULE=/etc/udev/rules.d/99-cyd-sysmon.rules
if [ "$1" = "--remove" ]; then
    systemctl --user stop 'cyd-sysmon@*' 2>/dev/null || true
    rm -f "$UNIT"; sudo rm -f "$RULE"; sudo udevadm control --reload; systemctl --user daemon-reload
    echo "Đã gỡ"; exit 0
fi
python3 -c 'import serial' 2>/dev/null || sudo apt-get install -y python3-serial
id -nG | grep -qw dialout || { sudo usermod -aG dialout "$USER"; echo "Đã thêm $USER vào nhóm dialout: đăng xuất/đăng nhập lại 1 lần"; }
mkdir -p "$(dirname "$UNIT")"
cat > "$UNIT" <<U
[Unit]
Description=CYD sysmon on /dev/%I
BindsTo=dev-%i.device
After=dev-%i.device

[Service]
ExecStart=/usr/bin/python3 -u $DIR/scripts/sysmon-host.py -p /dev/%I
Restart=on-failure
RestartSec=3
U
sudo tee "$RULE" >/dev/null <<R
SUBSYSTEM=="tty", ATTRS{idVendor}=="1a86", ATTRS{idProduct}=="7523", ENV{ID_MM_DEVICE_IGNORE}="1", TAG+="systemd", ENV{SYSTEMD_USER_WANTS}+="cyd-sysmon@%k.service"
R
sudo udevadm control --reload
systemctl --user daemon-reload
sudo udevadm trigger --subsystem-match=tty --action=add
echo "Xong. Log: journalctl --user -u 'cyd-sysmon@*' -f"
