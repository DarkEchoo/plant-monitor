#!/bin/bash
# b8-report.sh T: with nothing running, make the soak report and the test
# folder's MANIFEST.sha256, then re-check the soak evidence and the unit.
# Step 8 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: writes report.txt, report.stderr and MANIFEST.sha256 in
# T and appends to NOTE.txt; re-verifies the soak manifest (10 entries)
# and that the unit is still inactive and disabled.
set -euo pipefail
T=$1
B=$HOME/plant-monitor/build
unit=plant-monitor@plantmonitor.service
M=$HOME/plant-monitor-evidence/manifest-soak-20261204-173359.sha256

# fail MSG: print and stop.
fail() { echo "FAIL: $*"; exit 1; }

[ -e "$T/STOP_MONITORS" ] || fail "stop step not done"
[ ! -e "$T/MANIFEST.sha256" ] || fail "manifest already made"
[ -z "$(pgrep -a plant- || true)" ] || fail "plant- processes running"
[ -z "$(pgrep -a -x vmstat || true)" ] || fail "vmstat running"
[ -z "$(pgrep -a -x yes || true)" ] || fail "yes running"
. "$T/monitors.pids"
! tr '\0' ' ' < "/proc/$thermal_pid/cmdline" 2>/dev/null | grep -q thermal-monitor || fail "thermal monitor running"
[ -z "$(pgrep -af thermal-monitor.sh || true)" ] || fail "a thermal monitor is running"

rc=0
"$B/plant-soak-report" --recorder-log "$T/recorder/recorder.log" \
    --hub-log "$T/run/hub.log" --light-log "$T/run/light.log" --soil-log "$T/run/soil.log" \
    --store "$T"/data/plant-*.log > "$T/report.txt" 2> "$T/report.stderr" || rc=$?
echo "report exit=$rc" | tee -a "$T/NOTE.txt"
grep -E 'report=(run|process|instance|readings|losses|latency|finding|summary)' "$T/report.txt"
[ ! -s "$T/report.stderr" ] || { cat "$T/report.stderr"; }

(cd "$T" && find . -type f ! -name MANIFEST.sha256 -print0 | sort -z |
    xargs -0 sha256sum > MANIFEST.sha256)
echo "manifest_entries=$(wc -l < "$T/MANIFEST.sha256")"
(cd "$T" && sha256sum -c --quiet MANIFEST.sha256) || fail "test manifest does not verify"

soak_ok=$(sha256sum -c "$M" 2>&1 | grep -c ': OK$' || true)
echo "soak_manifest_ok_entries=$soak_ok"
[ "$soak_ok" -eq 10 ] || fail "soak evidence changed"
a=$(systemctl is-active "$unit" 2>&1 || true); e=$(systemctl is-enabled "$unit" 2>&1 || true)
echo "unit is-active=$a is-enabled=$e"
[ "$a" = inactive ] && [ "$e" = disabled ] || fail "unit state changed"
[ "$rc" -eq 0 ] || fail "report exit $rc"
basename "$T"
echo "REPORT PASS"
