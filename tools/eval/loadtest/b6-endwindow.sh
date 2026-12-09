#!/bin/bash
# b6-endwindow.sh T: while the load still runs (1700-1790 s after it
# started), mark LOAD_TO_MONO_NS; then wait for the load to end by itself.
# Step 6 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Exit status: 0 WINDOW PASS; 2 if run before 1700 s (run it again
# later); 1 for any failure. Writes window_end_marked and appends to
# NOTE.txt. Used instead: b6r-reconstruct.sh on 2026-12-07 (README).
set -euo pipefail
T=$1

# fail MSG: print and stop.
fail() { echo "FAIL: $*"; exit 1; }

[ ! -e "$T/window_end_marked" ] || fail "window end already marked"
start=$(cat "$T/load_start_epoch")
elapsed=$(( $(date +%s) - start ))
echo "elapsed_since_load_start_s=$elapsed"
[ "$elapsed" -ge 1700 ] || { echo "TOO EARLY: wait $((1700 - elapsed)) s more"; exit 2; }
[ "$elapsed" -le 1790 ] || fail "too late: the load may have ended before the window end"
[ "$(pgrep -c -x yes || true)" -eq 4 ] || fail "load not fully running"
TO=$(grep ' event=heartbeat ' "$T/run/light.log" | tail -1 | sed -E 's/.*scheduled_mono_ns=([0-9]+).*/\1/')
[ -n "$TO" ] || fail "no light heartbeat to mark the window end"
echo "LOAD_TO_MONO_NS=$TO" | tee -a "$T/NOTE.txt"
touch "$T/window_end_marked"
echo "at window end: yes_running=$(pgrep -c -x yes) $(uptime)" | tee -a "$T/NOTE.txt"
tail -1 "$T/thermal.txt" | tee -a "$T/NOTE.txt"

# The load ends at 1800 s; wait up to 120 s more for every load PID.
for i in $(seq 120); do
    left=0
    for p in $(cat "$T/load.pids"); do [ -d "/proc/$p" ] && left=1; done
    [ "$left" -eq 0 ] && break
    sleep 1
done
[ "$left" -eq 0 ] || fail "load still running after 120 s"
[ -z "$(pgrep -a -x yes || true)" ] || fail "a yes process is still running"
echo "load ended $(date --iso-8601=ns)" | tee -a "$T/NOTE.txt"
echo "WINDOW PASS"
