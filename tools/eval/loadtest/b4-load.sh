#!/bin/bash
# b4-load.sh T: start the thermal and vmstat monitors and 4 x
# 'timeout 1800 yes', record their PIDs, then mark LOAD_FROM_MONO_NS.
# Step 4 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: starts the thermal and vmstat monitors and four
# 'timeout 1800 yes' processes (all four cores busy for 30 minutes);
# writes monitors.pids, load.pids, load_start_epoch, thermal.txt,
# vmstat.txt and appends to NOTE.txt. The window starts at the newest
# light heartbeat's scheduled_mono_ns.
set -euo pipefail
T=$1

# fail MSG: print and stop.
fail() { echo "FAIL: $*"; exit 1; }

# comm_is PID NAME: the process PID exists and its name is NAME.
comm_is() { [ "$(cat "/proc/$1/comm" 2>/dev/null || true)" = "$2" ]; }

[ -f "$T/NOTE.txt" ] || fail "not a test folder: $T"
[ ! -e "$T/monitors.pids" ] && [ ! -e "$T/load.pids" ] || fail "load already started once"
[ "$(pgrep -c plant- || true)" -eq 5 ] || fail "expected 5 plant- processes"
[ "$(pgrep -a plant- | grep -vc -- "$T" || true)" -eq 0 ] || fail "foreign plant- process"
[ -z "$(pgrep -a -x yes || true)" ] || fail "yes already running"
[ -z "$(pgrep -a -x vmstat || true)" ] || fail "vmstat already running"

setsid nohup sh "$T/thermal-monitor.sh" 250 "$T/STOP_MONITORS" > "$T/thermal.txt" 2>&1 < /dev/null &
tp=$!
setsid nohup vmstat -t 10 250 > "$T/vmstat.txt" 2>&1 < /dev/null &
vp=$!
printf 'thermal_pid=%s\nvmstat_pid=%s\n' "$tp" "$vp" > "$T/monitors.pids"
date +%s > "$T/load_start_epoch"
echo "load start $(date --iso-8601=ns)" >> "$T/NOTE.txt"
for i in 1 2 3 4; do
    setsid nohup timeout 1800 yes > /dev/null 2>&1 < /dev/null &
    echo "$!" >> "$T/load.pids"
done
sleep 15

comm_is "$tp" sh || fail "thermal monitor $tp not running"
comm_is "$vp" vmstat || fail "vmstat $vp not running"
for p in $(cat "$T/load.pids"); do comm_is "$p" timeout || fail "load $p not running"; done
[ "$(pgrep -c -x yes || true)" -eq 4 ] || fail "expected 4 yes"
FROM=$(grep ' event=heartbeat ' "$T/run/light.log" | tail -1 | sed -E 's/.*scheduled_mono_ns=([0-9]+).*/\1/')
[ -n "$FROM" ] || fail "no light heartbeat to mark the window start"
echo "LOAD_FROM_MONO_NS=$FROM" | tee -a "$T/NOTE.txt"
cat "$T/monitors.pids"; echo "load_pids=$(tr '\n' ' ' < "$T/load.pids")"
uptime
tail -2 "$T/thermal.txt"
tail -2 "$T/vmstat.txt"
echo "LOAD PASS"
