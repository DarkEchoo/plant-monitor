#!/bin/bash
# b5-mid.sh T: read-only halfway check of the loaded test.
# Step 5 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: none. Exits 1 (MID FAIL) if any check fails.
set -uo pipefail
T=$1
bad=0

# need COND_TEXT RESULT: RESULT is yes, or record a failure.
need() { if [ "$2" = yes ]; then echo "OK   $1"; else echo "FAIL $1"; bad=1; fi }

start=$(cat "$T/load_start_epoch")
echo "elapsed_since_load_start_s=$(( $(date +%s) - start ))"
uptime
tail -3 "$T/thermal.txt"
tail -3 "$T/vmstat.txt"
grep ' event=sample ' "$T/recorder/recorder.log" | tail -1
need "4 yes running" "$([ "$(pgrep -c -x yes)" -eq 4 ] && echo yes || echo no)"
need "5 plant- processes" "$([ "$(pgrep -c plant-)" -eq 5 ] && echo yes || echo no)"
need "no child_exit/hung/restart" "$([ "$(grep -cE 'child_exit|child_hung|restart_scheduled' "$T/run/supervisor.log")" -eq 0 ] && echo yes || echo no)"
need "all samples valid" "$([ "$(cat "$T/run/light.log" "$T/run/soil.log" | grep ' event=sample ' | grep -vc ' valid=1 ')" -eq 0 ] && echo yes || echo no)"
echo "max_missed_ticks light=$(grep ' event=heartbeat ' "$T/run/light.log" | tail -1 | sed -E 's/.*missed_ticks=([0-9]+).*/\1/') soil=$(grep ' event=heartbeat ' "$T/run/soil.log" | tail -1 | sed -E 's/.*missed_ticks=([0-9]+).*/\1/')"
[ "$bad" -eq 0 ] && echo "MID PASS" || { echo "MID FAIL"; exit 1; }
