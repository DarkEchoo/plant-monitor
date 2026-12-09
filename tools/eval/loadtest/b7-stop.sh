#!/bin/bash
# b7-stop.sh T: after 60 s without load, stop the recorder, then the
# supervisor (only this test's PIDs), then the monitors; check that every
# one has exited before anything is checksummed.
# Step 7 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: stops this test's recorder and supervisor (SIGTERM by
# PID, found by the test folder in their command lines) and its monitors
# (stop file, then vmstat by recorded PID); appends to NOTE.txt.
set -euo pipefail
T=$1

# fail MSG: print and stop.
fail() { echo "FAIL: $*"; exit 1; }

# wait_gone PID SECONDS: 0 once PID has exited, 1 if still there.
wait_gone() {
    local i
    for i in $(seq "$2"); do [ -d "/proc/$1" ] || return 0; sleep 1; done
    [ ! -d "/proc/$1" ]
}

[ -e "$T/window_end_marked" ] || fail "window end not marked yet"
[ -z "$(pgrep -a -x yes || true)" ] || fail "load still running"
sleep 60

rec=$(pgrep -f -- "--out-dir $T/recorder" || true)
sup=$(pgrep -f -- "--run-dir $T/run" || true)
echo "stopping recorder=$rec supervisor=$sup"
[ "$(echo $rec | wc -w)" -eq 1 ] && [ "$(echo $sup | wc -w)" -eq 1 ] || fail "expected one PID each"
kill -TERM "$rec"
wait_gone "$rec" 15 || fail "recorder did not exit"
kill -TERM "$sup"
wait_gone "$sup" 60 || fail "supervisor did not exit"
[ -z "$(pgrep -a plant- || true)" ] || { pgrep -a plant-; fail "plant- processes left"; }
echo "programs stopped $(date --iso-8601=ns)" >> "$T/NOTE.txt"

# still_running PID WORD: PID exists and its command line contains WORD
# (a PID reused by an unrelated process does not count).
still_running() { tr '\0' ' ' < "/proc/$1/cmdline" 2>/dev/null | grep -q -- "$2"; }

# wait_stopped PID WORD SECONDS: 0 once PID no longer runs WORD.
wait_stopped() {
    local i
    for i in $(seq "$3"); do still_running "$1" "$2" || return 0; sleep 1; done
    ! still_running "$1" "$2"
}

# Monitors: the thermal loop ends at the stop file (within 10 s);
# vmstat is stopped by its recorded PID, checked by name first.
. "$T/monitors.pids"
touch "$T/STOP_MONITORS"
if still_running "$vmstat_pid" vmstat; then
    kill -TERM "$vmstat_pid"
fi
wait_stopped "$vmstat_pid" vmstat 15 || fail "vmstat did not exit"
wait_stopped "$thermal_pid" thermal-monitor 20 || fail "thermal monitor did not exit"
[ -z "$(pgrep -a -x vmstat || true)" ] || fail "a vmstat is still running"
echo "monitors stopped $(date --iso-8601=ns)" >> "$T/NOTE.txt"
echo "thermal after stop:" >> "$T/NOTE.txt"
sh "$T/thermal-monitor.sh" 1 >> "$T/NOTE.txt"
echo "stopped $(date --iso-8601=ns)" >> "$T/NOTE.txt"

grep -E 'stop_requested|child_term|child_exit|supervisor_exit' "$T/run/supervisor.log"
grep -qE 'event=supervisor_exit .* status=0 ' "$T/run/supervisor.log" || fail "supervisor did not exit 0"
[ "$(grep -c 'event=child_exit' "$T/run/supervisor.log" || true)" -eq 3 ] || fail "expected 3 child_exit"
[ "$(grep 'event=child_exit' "$T/run/supervisor.log" | grep -vc 'exit_status=0' || true)" -eq 0 ] || fail "a child did not exit 0"
tail -1 "$T/recorder/recorder.log"
tail -1 "$T/recorder/recorder.log" | grep -q ' event=stop ' || fail "recorder has no stop line"
tail -3 "$T/NOTE.txt"
echo "STOP PASS"
