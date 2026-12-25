#!/bin/sh
# Wi-Fi: power saving off for every Wi-Fi connection, and a 30 s check that reconnects any Wi-Fi device NetworkManager has given up on.
# Usage, on the Pi: sudo sh tools/wifi-setup.sh   (safe to run again; it overwrites its own files and changes nothing else)
# Why: the USB Wi-Fi dongle (RTL8188EUS, rtl8xxxu) loses the router every few minutes even at a good signal. When a drop lands in the
# 4-way handshake, NetworkManager reads the timeout as a wrong password ("no-secrets"), marks the connection failed and never retries,
# so the Pi stayed off Wi-Fi until a reboot. The check below undoes that; power saving off makes the drops rarer.
set -e

# 1. power saving off: the default for every Wi-Fi connection (also future ones), and set on each existing one
cat > /etc/NetworkManager/conf.d/wifi-powersave-off.conf <<'EOF'
[connection]
wifi.powersave=2
EOF
nmcli -t -f NAME,TYPE c show | while IFS=: read -r name type; do
  [ "$type" = "802-11-wireless" ] || continue
  nmcli c modify "$name" 802-11-wireless.powersave 2 && echo "powersave off: $name"
done

# 2. reconnect check
cat > /usr/local/sbin/wifi-reconnect <<'EOF'
#!/bin/sh
# A Wi-Fi device that NetworkManager left "disconnected" (e.g. after a handshake timeout it treats as a wrong password, it never retries):
# ask it to connect again; it picks the best known network in range. Devices in use, unavailable or unmanaged are left alone.
nmcli -t -f DEVICE,TYPE,STATE dev | while IFS=: read -r dev type state; do
  [ "$type" = "wifi" ] && [ "$state" = "disconnected" ] || continue
  # never touch the phone's access point interface (hostapd, or an NM access-point profile bound to it)
  grep -qsx "interface=$dev" /etc/hostapd/*.conf && continue
  for c in $(nmcli -t -f UUID,TYPE c show | awk -F: '$2=="802-11-wireless"{print $1}'); do
    [ "$(nmcli -g 802-11-wireless.mode,connection.interface-name c show "$c" | tr '\n' :)" = "ap:$dev:" ] && continue 2
  done
  if timeout 45 nmcli device connect "$dev" >/dev/null 2>&1; then
    logger -t wifi-reconnect "$dev was disconnected: reconnected ($(nmcli -g GENERAL.CONNECTION dev show "$dev"))"
  else
    logger -t wifi-reconnect "$dev was disconnected: no known network answered"
  fi
done
EOF
chmod 755 /usr/local/sbin/wifi-reconnect

cat > /etc/systemd/system/wifi-reconnect.service <<'EOF'
[Unit]
Description=Reconnect Wi-Fi devices NetworkManager gave up on
After=NetworkManager.service

[Service]
Type=oneshot
ExecStart=/usr/local/sbin/wifi-reconnect
EOF
cat > /etc/systemd/system/wifi-reconnect.timer <<'EOF'
[Unit]
Description=Check Wi-Fi every 30 s

[Timer]
OnBootSec=60
OnUnitActiveSec=30
AccuracySec=5

[Install]
WantedBy=timers.target
EOF
systemctl daemon-reload
systemctl enable --now wifi-reconnect.timer
systemctl is-active wifi-reconnect.timer
