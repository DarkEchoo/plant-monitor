#!/bin/bash
# b3-start.sh T: start plant-supervisor (unit's child arguments, test
# folders) and the recorder, wait 75 s, then check everything started.
# Step 3 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: starts plant-supervisor (which starts the hub and both
# captures on the real sensors, bus 1) and plant-soak-recorder, detached,
# all writing only inside T; appends their start lines to NOTE.txt. On a
# failed check it exits without stopping them: run b-abort.sh T.
set -euo pipefail
T=$1
B=$HOME/plant-monitor/build
unit=plant-monitor@plantmonitor.service

# fail MSG: print and stop (b-abort.sh stops anything already started).
fail() { echo "FAIL: $*"; exit 1; }

[ -d "$T/run" ] && [ -d "$T/data" ] && [ -f "$T/NOTE.txt" ] || fail "not a test folder: $T"
[ ! -e "$T/recorder" ] || fail "$T/recorder already exists (the recorder needs a new folder)"
[ "$(systemctl is-active "$unit" 2>&1 || true)" = inactive ] || fail "unit not inactive"
[ -z "$(pgrep -a plant- || true)" ] || fail "plant- processes already running"

setsid nohup "$B/plant-supervisor" --run-dir "$T/run" \
    -- hub:last:hb=hub "$B/plant-hub" --data-dir "$T/data" \
    -- light:hb=light "$B/plant-capture" --sensor light --bus 1 --hub-socket "$T/data/hub.sock" \
    -- soil:hb=soil "$B/plant-capture" --sensor soil --bus 1 --hub-socket "$T/data/hub.sock" \
    >> "$T/run/supervisor.log" 2>&1 < /dev/null &
echo "supervisor start $(date --iso-8601=ns) pid=$!" >> "$T/NOTE.txt"
sleep 5
setsid nohup "$B/plant-soak-recorder" --out-dir "$T/recorder" --expect-supervisor \
    --hub-log "$T/run/hub.log" --light-log "$T/run/light.log" --soil-log "$T/run/soil.log" \
    > "$T/recorder.stdout" 2>&1 < /dev/null &
echo "recorder start $(date --iso-8601=ns) pid=$!" >> "$T/NOTE.txt"
sleep 70

sup=$(pgrep -f -- "--run-dir $T/run" || true)
rec=$(pgrep -f -- "--out-dir $T/recorder" || true)
echo "supervisor_pid=$sup recorder_pid=$rec" | tee -a "$T/NOTE.txt"
[ "$(echo $sup | wc -w)" -eq 1 ] || fail "expected one supervisor, got [$sup]"
[ "$(echo $rec | wc -w)" -eq 1 ] || fail "expected one recorder, got [$rec]"
pgrep -a plant-
[ "$(pgrep -c plant- || true)" -eq 5 ] || fail "expected 5 plant- processes"
[ "$(pgrep -a plant- | grep -vc -- "$T" || true)" -eq 0 ] || fail "a plant- process without the test folder in its command line"

grep -E 'child_start|heartbeat_first' "$T/run/supervisor.log"
[ "$(grep -c 'event=child_start' "$T/run/supervisor.log" || true)" -eq 3 ] || fail "expected 3 child_start"
[ "$(grep -c 'event=heartbeat_first' "$T/run/supervisor.log" || true)" -eq 3 ] || fail "expected 3 heartbeat_first"
[ "$(grep -cE 'child_exit|child_hung|restart_scheduled' "$T/run/supervisor.log" || true)" -eq 0 ] || fail "a child exited, hung or restarted"

[ -s "$T/recorder/recorder.log" ] || fail "recorder.log missing or empty"
[ ! -s "$T/recorder.stdout" ] || { cat "$T/recorder.stdout"; fail "recorder wrote to stdout/stderr"; }
grep -q ' event=start ' "$T/recorder/recorder.log" || fail "no recorder start line"
grep ' event=sample ' "$T/recorder/recorder.log" | tail -1
grep ' event=sample ' "$T/recorder/recorder.log" | tail -1 | grep -q 'matched=4' || fail "recorder does not see all 4 processes"

ls -ld "$T/recorder"; ls -l "$T/recorder"
light_n=$(grep -c ' event=sample ' "$T/run/light.log" || true)
soil_n=$(grep -c ' event=sample ' "$T/run/soil.log" || true)
bad_n=$(cat "$T/run/light.log" "$T/run/soil.log" | grep ' event=sample ' | grep -vc ' valid=1 ' || true)
nonlive=$(cat "$T/run/"*.log | grep -vc '^LIVE ' || true)
echo "light_samples=$light_n soil_samples=$soil_n invalid=$bad_n non_LIVE_lines=$nonlive"
[ "$light_n" -ge 6 ] && [ "$soil_n" -ge 1 ] || fail "too few samples"
[ "$bad_n" -eq 0 ] || fail "invalid samples"
[ "$nonlive" -eq 0 ] || fail "lines not labelled LIVE"
echo "START PASS"
