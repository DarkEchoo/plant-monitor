#!/bin/bash
# b2-setup.sh: create a NEW test folder, the thermal monitor and NOTE.txt.
# Prints T=<folder>. Exits non-zero on any failure.
# Step 2 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: creates ~/loadtest-<time>/ (mode 700) with run/, data/,
# thermal-monitor.sh and NOTE.txt. Refuses to run while the unit or any
# plant- process is active. Pass the printed T to every later step.
set -euo pipefail
unit=plant-monitor@plantmonitor.service

# fail MSG: print and stop.
fail() { echo "FAIL: $*"; exit 1; }

[ "$(systemctl is-active "$unit" 2>&1 || true)" = inactive ] || fail "unit not inactive"
[ -z "$(pgrep -a plant- || true)" ] || fail "plant- processes running"

T=$HOME/loadtest-$(date +%Y%m%d-%H%M%S)
mkdir -m 700 "$T" || fail "mkdir $T (must be new)"
mkdir -m 700 "$T/run" "$T/data"

cat > "$T/thermal-monitor.sh" <<'EOF'
#!/bin/sh
# thermal-monitor.sh MAX [STOPFILE]: one line every 10 s with CPU
# temperature, cpu0 frequency and firmware throttle flags; at most MAX
# lines, ending early once STOPFILE exists. Read-only; none = unreadable.
max=$1
stop=${2:-}
i=0
while [ "$i" -lt "$max" ] && { [ -z "$stop" ] || [ ! -e "$stop" ]; }; do
  temp=$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null) || temp=none
  freq=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null) || freq=none
  src=vcgencmd
  thr=$(vcgencmd get_throttled 2>/dev/null | sed -n 's/^throttled=//p')
  if [ -z "$thr" ]; then
    src=sysfs
    thr=$(cat /sys/devices/platform/soc/soc:firmware/get_throttled 2>/dev/null)
  fi
  if [ -z "$thr" ]; then thr=none; src=none; fi
  echo "LIVE event=thermal realtime=$(date --iso-8601=ns) temp_mC=$temp freq_kHz=$freq throttled=$thr throttled_source=$src"
  i=$((i + 1))
  if [ "$i" -lt "$max" ]; then sleep 10; fi
done
EOF

{
    echo "LIVE loaded CPU test, by hand under plant-supervisor; load = 4 x 'yes >/dev/null' for 1800 s"
    echo "T=$T"
    date --iso-8601=ns
    uname -a
    echo "boot_id=$(cat /proc/sys/kernel/random/boot_id)"
    echo "head=$(git -C "$HOME/plant-monitor" rev-parse HEAD)"
    uptime
    echo "governor=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo none) max_kHz=$(cat /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq 2>/dev/null || echo none)"
    echo "thermal before start:"
    sh "$T/thermal-monitor.sh" 1
} > "$T/NOTE.txt" 2>&1
cat "$T/NOTE.txt"
echo "T=$T"
echo "SETUP PASS"
