#!/bin/bash
# b-abort.sh T: emergency stop of THIS test only (its load, monitors,
# recorder and supervisor, found by recorded PID or by the test folder in
# the command line). Never touches the service or other folders.
# Emergency stop for the loaded-test procedure (tools/eval/README.md); run
# on the Pi as the product user. Sends SIGTERM only to PIDs it can tie to T.
set -uo pipefail
T=$1
[ -f "$T/NOTE.txt" ] || { echo "not a test folder: $T"; exit 1; }
echo "ABORT $(date --iso-8601=ns)" >> "$T/NOTE.txt"
if [ -f "$T/load.pids" ]; then
    for p in $(cat "$T/load.pids"); do
        [ "$(cat "/proc/$p/comm" 2>/dev/null)" = timeout ] && kill -TERM "$p"
    done
fi
touch "$T/STOP_MONITORS"
if [ -f "$T/monitors.pids" ]; then
    . "$T/monitors.pids"
    [ "$(cat "/proc/$vmstat_pid/comm" 2>/dev/null)" = vmstat ] && kill -TERM "$vmstat_pid"
fi
rec=$(pgrep -f -- "--out-dir $T/recorder"); [ -n "$rec" ] && kill -TERM $rec
sleep 3
sup=$(pgrep -f -- "--run-dir $T/run"); [ -n "$sup" ] && kill -TERM $sup
sleep 20
pgrep -a plant- || echo "no plant- processes left"
pgrep -a -x yes || echo "no yes left"
pgrep -a -x vmstat || echo "no vmstat left"
