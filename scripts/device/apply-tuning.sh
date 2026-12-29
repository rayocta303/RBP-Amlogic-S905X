#!/bin/sh
set -e

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

# Disable unnecessary background services & timers
systemctl disable --now \
  unattended-upgrades.service \
  vnstat.service \
  rpcbind.service rpcbind.socket \
  rsyslog.service \
  apt-daily.timer apt-daily-upgrade.timer \
  man-db.timer dpkg-db-backup.timer e2scrub_all.timer fstrim.timer 2>/dev/null || true

# Install sysctl tuning
cp "$SCRIPT_DIR/99-rblive4-audio.conf" /etc/sysctl.d/99-rblive4-audio.conf
sysctl -p /etc/sysctl.d/99-rblive4-audio.conf

# Install CPU governor & USB IRQ tuning service
cp "$SCRIPT_DIR/os-tune.sh" /opt/rblive4/os-tune.sh
chmod +x /opt/rblive4/os-tune.sh
cp "$SCRIPT_DIR/rblive4-tune.service" /etc/systemd/system/rblive4-tune.service

# High priority for rblive4 audio/player
mkdir -p /etc/systemd/system/rblive4.service.d
cat > /etc/systemd/system/rblive4.service.d/audio-rt.conf << 'EOF'
[Service]
Nice=-15
IOSchedulingClass=realtime
IOSchedulingPriority=0
CPUWeight=500
LimitMEMLOCK=infinity
OOMScoreAdjust=-500
EOF

# Low priority for supporting web/VNC services
mkdir -p /etc/systemd/system/rblive4-conf.service.d
cat > /etc/systemd/system/rblive4-conf.service.d/lowprio.conf << 'EOF'
[Service]
Nice=15
IOSchedulingClass=idle
CPUWeight=20
EOF

for u in rblive4-vnc rblive4-webvnc; do
    mkdir -p "/etc/systemd/system/${u}.service.d"
    cat > "/etc/systemd/system/${u}.service.d/lowprio.conf" << 'EOF'
[Service]
Nice=10
CPUWeight=30
IOSchedulingClass=best-effort
IOSchedulingPriority=6
EOF
done

systemctl daemon-reload
systemctl enable --now rblive4-tune.service
