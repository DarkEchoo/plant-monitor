#!/bin/sh
# capture-timing.sh RUN_DIR [FROM_MONO_NS TO_MONO_NS]
# Read-only timing analysis of plant-capture text logs (light.log, soil.log).
#   wake delay = heartbeat mono_ns - scheduled_mono_ns, ticks >= 1
#                (tick 0 has no sleep before it: counted, not used)
#   spacing    = mono_ns between consecutive sample lines of one run
#                (a sample with seq=1 starts a new run)
# Optional window: heartbeats whose scheduled_mono_ns, and samples whose
# mono_ns, is in [FROM, TO).
# Lines with a missing or non-numeric field are counted as malformed and
# never used; samples with mono_ns=none are counted as no_clock. A line
# that cannot be placed in the window is counted over the whole log: a
# heartbeat without a numeric tick or scheduled_mono_ns, and any such
# sample. A heartbeat with a schedule is counted only inside the window.
# Percentiles: nearest rank, rank = ceil(p * n / 100) on the sorted values.
# Every result line starts with the data label of the lines it used:
# LIVE, SIMULATED, MIXED (both) or UNLABELED (CLAUDE.md: label all output).
set -eu
dir=$1
from=${2:-0}
to=${3:-99999999999999999}
export LC_ALL=C
tmp=$(mktemp -d "${TMPDIR:-/tmp}/capture-timing.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

# stats: stdin one integer (ns) per line; $1 is the label file.
stats() {
    sort -n | awk -v label="$(cat "$1")" '
        { v[NR] = $1 }
        END {
            n = NR
            if (n == 0) { printf "%s n=0\n", label; exit }
            r50 = int((50 * n + 99) / 100)
            r95 = int((95 * n + 99) / 100)
            r99 = int((99 * n + 99) / 100)
            printf "%s n=%d min_ns=%d p50_ns=%d p95_ns=%d p99_ns=%d max_ns=%d\n",
                label, n, v[1], v[r50], v[r95], v[r99], v[n]
        }'
}

# Shared awk: label() turns the counts of used lines into one label.
LABEL_AWK='
function note_label() {
    if ($1 == "LIVE") live++
    else if ($1 == "SIMULATED") sim++
    else unl++
}
function label() {
    if (live > 0 && sim > 0) return "MIXED"
    if (sim > 0) return "SIMULATED"
    if (live > 0 && unl == 0) return "LIVE"
    return "UNLABELED"
}'

for s in light soil; do
    f=$dir/$s.log
    echo "== $s: wake delay (heartbeat mono_ns - scheduled_mono_ns), ticks >= 1"
    awk -v from="$from" -v to="$to" -v lf="$tmp/label" "$LABEL_AWK"'
        $3 != "event=heartbeat" { next }
        {
            tick = ""; sch = ""; mono = ""; merr = 0; missed = ""
            for (i = 4; i <= NF; i++) {
                split($i, kv, "=")
                if (kv[1] == "tick") tick = kv[2]
                else if (kv[1] == "scheduled_mono_ns") sch = kv[2]
                else if (kv[1] == "mono_ns") mono = kv[2]
                else if (kv[1] == "mono_errno") merr = 1
                else if (kv[1] == "missed_ticks") missed = kv[2]
            }
            # A line without a numeric tick or schedule is counted, never used.
            if (tick !~ /^[0-9]+$/ || sch !~ /^[0-9]+$/) { malformed++; next }
            if (sch + 0 < from + 0 || sch + 0 >= to + 0) next
            if (tick == "0") { tick0++; next }
            if (merr || mono == "none") { noclock++; next }
            if (mono !~ /^[0-9]+$/) { malformed++; next }
            note_label()
            d = mono - sch
            if (d < 0) neg++
            print d
            if (missed + 0 > maxmissed) maxmissed = missed + 0
        }
        END {
            print label() > lf
            printf "%s live=%d simulated=%d unlabeled=%d tick0_excluded=%d no_clock=%d malformed=%d negative=%d max_missed_ticks=%d\n",
                label(), live, sim, unl, tick0, noclock, malformed, neg, maxmissed > "/dev/stderr"
        }' "$f" > "$tmp/values"
    stats "$tmp/label" < "$tmp/values"

    echo "== $s: spacing between consecutive samples within one run"
    awk -v from="$from" -v to="$to" -v lf="$tmp/label" "$LABEL_AWK"'
        $3 != "event=sample" { next }
        {
            seq = ""; mono = ""
            for (i = 4; i <= NF; i++) {
                split($i, kv, "=")
                if (kv[1] == "seq") seq = kv[2]
                else if (kv[1] == "mono_ns") mono = kv[2]
            }
            # No clock: counted (anywhere in the log, since it cannot be
            # placed in the window), and the spacing then bridges it.
            if (mono == "none") { noclock++; next }
            if (mono !~ /^[0-9]+$/ || seq !~ /^[0-9]+$/) { malformed++; next }
            if (mono + 0 < from + 0 || mono + 0 >= to + 0) next
            note_label()
            if (seq == "1") { runs++; have = 0 }
            if (have) print mono - prev
            prev = mono; have = 1
        }
        END {
            print label() > lf
            printf "%s live=%d simulated=%d unlabeled=%d runs_started_in_range=%d no_clock_whole_log=%d malformed=%d\n",
                label(), live, sim, unl, runs, noclock, malformed > "/dev/stderr"
        }' "$f" > "$tmp/values"
    stats "$tmp/label" < "$tmp/values"
done
