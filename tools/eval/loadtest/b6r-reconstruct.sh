#!/bin/bash
# b6r-reconstruct.sh T: the window end was not marked live (the Mac-side
# timer ran late). Rebuild LOAD_TO_MONO_NS from the test's own logs, check
# it against vmstat, and append the method and result to NOTE.txt.
# Step 6r of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
set -euo pipefail
T=$1

# fail MSG: print and stop without writing anything.
fail() { echo "FAIL: $*"; exit 1; }

[ -f "$T/NOTE.txt" ] || fail "not a test folder: $T"
[ ! -e "$T/window_end_marked" ] || fail "window end already marked"
[ -z "$(pgrep -a -x yes || true)" ] || fail "load still running"

# 1. Load start, realtime ns, from NOTE.txt ("load start <ISO with ns>").
start_iso=$(sed -n 's/^load start //p' "$T/NOTE.txt" | tr ',' '.')
[ -n "$start_iso" ] || fail "no load start line"
start_real_ns=$(date -d "$start_iso" +%s%N)

# 2. Realtime - monotonic offset from the first and last light samples
#    (each sample line carries wall_ns and mono_ns).
read -r w1 m1 < <(grep ' event=sample ' "$T/run/light.log" | head -1 |
    sed -E 's/.*wall_ns=([0-9]+) mono_ns=([0-9]+).*/\1 \2/')
read -r w2 m2 < <(grep ' event=sample ' "$T/run/light.log" | tail -1 |
    sed -E 's/.*wall_ns=([0-9]+) mono_ns=([0-9]+).*/\1 \2/')
off1=$((w1 - m1))
off2=$((w2 - m2))
drift=$((off2 - off1))
[ "${drift#-}" -lt 1000000 ] || fail "offset drift $drift ns (over 1 ms)"
start_mono_ns=$((start_real_ns - off1))

# 3. Window: FROM (marked live) to FROM + 1770 s (the planned end:
#    15 s + 1770 s after load start, before the 1800 s timeout).
FROM=$(sed -n 's/^LOAD_FROM_MONO_NS=//p' "$T/NOTE.txt")
[ -n "$FROM" ] || fail "no LOAD_FROM_MONO_NS"
TO=$((FROM + 1770000000000))
from_after_start_ns=$((FROM - start_mono_ns))
to_after_start_ns=$((TO - start_mono_ns))
grep -q " event=heartbeat tick=[0-9]* scheduled_mono_ns=$TO " "$T/run/light.log" ||
    fail "no light heartbeat scheduled exactly at $TO"
ticks=$(awk -v f="$FROM" -v t="$TO" '$3 == "event=heartbeat" {
        for (i = 4; i <= NF; i++) { split($i, kv, "=")
            if (kv[1] == "scheduled_mono_ns" && kv[2] + 0 >= f + 0 && kv[2] + 0 <= t + 0) n++ } }
        END { print n + 0 }' "$T/run/light.log")
[ "$to_after_start_ns" -ge 1700000000000 ] && [ "$to_after_start_ns" -le 1790000000000 ] ||
    fail "window end not 1700-1790 s after load start"

# 4. vmstat check: every 10 s row from load start until 10 s after the
#    window end shows the CPU busy (idle <= 5 %).
to_real_s=$(( (TO + off1) / 1000000000 ))
start_s=$(( start_real_ns / 1000000000 ))
to_hms=$(date -d "@$to_real_s" +%H:%M:%S)
read -r rows maxid lastbusy < <(awk -v a="$(date -d "@$start_s" +%H:%M:%S)" \
    -v b="$(date -d "@$((to_real_s + 10))" +%H:%M:%S)" '
    function s(t,  x) { split(t, x, ":"); return x[1] * 3600 + x[2] * 60 + x[3] }
    /^ *[0-9]/ { t = s($20)
        if (t > s(a) && t <= s(b)) { n++; if ($15 > mx) mx = $15 }
        if ($15 <= 5) lb = $20 }
    END { print n + 0, mx + 0, lb }' "$T/vmstat.txt")
[ "$rows" -ge 170 ] && [ "$maxid" -le 5 ] || fail "vmstat: rows=$rows max_idle=$maxid"

{
    echo "--- RECONSTRUCTED window end, written $(date --iso-8601=seconds) after the test ---"
    echo "Why: step 6 was not run while the load ran (its timer ran on the Mac, which slept),"
    echo "so LOAD_TO_MONO_NS was not marked live. It is rebuilt here from this folder's logs."
    echo "load start (this file)             = $start_iso = ${start_real_ns} ns realtime"
    echo "realtime - mono offset, light seq 1 = ${off1} ns (wall_ns ${w1} - mono_ns ${m1})"
    echo "realtime - mono offset, last sample = ${off2} ns; drift ${drift} ns"
    echo "load start, monotonic               = ${start_mono_ns} ns"
    echo "LOAD_FROM (marked live)             = ${FROM} ns = load start + ${from_after_start_ns} ns"
    echo "rule: window end = FROM + 1770 s (planned end, 1700-1790 s after load start, before the 1800 s timeout)"
    echo "window end                          = ${TO} ns = load start + ${to_after_start_ns} ns, realtime ${to_hms}"
    echo "check: a light heartbeat is scheduled exactly at the window end; ${ticks} light ticks in [FROM, TO]"
    echo "check: vmstat rows from load start to window end + 10 s: ${rows}, max idle ${maxid}%; last busy row ${lastbusy}"
    echo "LOAD_TO_SOURCE=reconstructed"
    echo "LOAD_TO_MONO_NS=${TO}"
} | tee -a "$T/NOTE.txt"
echo "reconstructed" > "$T/window_end_marked"
echo "RECONSTRUCT PASS"
