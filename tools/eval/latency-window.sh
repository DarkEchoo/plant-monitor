#!/bin/sh
# latency-window.sh RUN_DIR [FROM_MONO_NS TO_MONO_NS]
# Read-only. Sample-to-storage latency (docs/design.md, "Sample-to-storage
# latency") for the readings whose capture mono_ns is in [FROM, TO):
#   mono_ns of the store_sync whose sequence range holds the reading
#   - the capture sample's mono_ns.
# Joins light.log/soil.log sample lines to hub.log accepted lines by sensor
# and source sequence (the n-th sample with a given seq matches the n-th
# accepted line with that source_sequence), then accepted sequence to
# store_sync's first..last range. It reads the hub's log, not the storage
# file. The join is exact only when no reading was dropped (no capture
# hub_drop line) and the hub started once: a drop before a capture restart
# shifts the matching, and a hub restart can reuse a sequence number.
# The summary line gives both counts. A latency over 60 s (the 59 s batch
# timer plus 1 s) cannot come from a correct match: it is counted as
# implausible and left out. A wrong match under 60 s cannot be detected.
# Check the report's stored and lost too. All lines must come from one boot.
# Percentiles: nearest rank.
# Every result line starts with the data label of the lines it used.
set -eu
dir=$1
from=${2:-0}
to=${3:-99999999999999999}
export LC_ALL=C
tmp=$(mktemp -d "${TMPDIR:-/tmp}/latency-window.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
for f in "$dir/hub.log" "$dir/light.log" "$dir/soil.log"; do
    [ -r "$f" ] || { echo "latency-window: cannot read $f" >&2; exit 1; }
done

for s in light soil; do
    awk -v from="$from" -v to="$to" -v want="$s" -v lf="$tmp/label" '
        # field: the value of key k on this line, or "" when it is absent.
        function field(k,   i, kv) {
            for (i = 4; i <= NF; i++) { split($i, kv, "="); if (kv[1] == k) return kv[2] }
            return ""
        }
        # note: count the data label of a line that was used.
        function note(l) { if (l == "LIVE") live++; else if (l == "SIMULATED") sim++; else unl++ }
        FILENAME ~ /hub\.log$/ && $3 == "event=store_sync" {
            a = field("first_sequence"); b = field("last_sequence"); m = field("mono_ns")
            if (a !~ /^[0-9]+$/ || b !~ /^[0-9]+$/ || m !~ /^[0-9]+$/) { badsync++; next }
            for (q = a + 0; q <= b + 0; q++) if (!(q in sync)) { sync[q] = m; slab[q] = $1 }
            next
        }
        FILENAME ~ /hub\.log$/ && $3 == "event=hub_start" { hubstarts++; next }
        FILENAME !~ /hub\.log$/ && $3 == "event=hub_drop" { drops++; next }
        FILENAME ~ /hub\.log$/ && $3 == "event=accepted" {
            if (field("sensor") != want) next
            src = field("source_sequence"); q = field("sequence")
            if (src !~ /^[0-9]+$/ || q !~ /^[0-9]+$/) { badacc++; next }
            k = src SUBSEP (++accn[src]); acc[k] = q; alab[k] = $1
            next
        }
        FILENAME !~ /hub\.log$/ && $3 == "event=sample" {
            src = field("seq"); m = field("mono_ns")
            if (src !~ /^[0-9]+$/) { badsam++; next }
            k = src SUBSEP (++samn[src])
            if (m !~ /^[0-9]+$/) { notime++; next }
            if (m + 0 < from + 0 || m + 0 >= to + 0) next
            if (!(k in acc)) { notacc++; next }
            q = acc[k]
            if (!(q in sync) || sync[q] + 0 < m + 0) { nosync++; next }
            if (sync[q] - m > 60000000000) { implausible++; next }   # see header
            note($1); note(alab[k]); note(slab[q])
            print sync[q] - m
        }
        END {
            lab = (live > 0 && sim > 0) ? "MIXED" : sim > 0 ? "SIMULATED" : (live > 0 && unl == 0) ? "LIVE" : "UNLABELED"
            print lab > lf
            printf "%s sensor=%s no_time=%d not_accepted=%d no_sync=%d implausible_over_60s=%d unreadable_lines=%d hub_starts=%d capture_hub_drops=%d\n",
                lab, want, notime, notacc, nosync, implausible, badsync + badacc + badsam, hubstarts, drops > "/dev/stderr"
        }' "$dir/hub.log" "$dir/$s.log" > "$tmp/values"
    sort -n "$tmp/values" | awk -v label="$(cat "$tmp/label")" -v s="$s" '
        { v[NR] = $1 }
        END {
            n = NR
            if (n == 0) { printf "%s sensor=%s latency n=0\n", label, s; exit }
            printf "%s sensor=%s latency n=%d min_ns=%d p50_ns=%d p95_ns=%d max_ns=%d\n",
                label, s, n, v[1], v[int((50 * n + 99) / 100)], v[int((95 * n + 99) / 100)], v[n]
        }'
done
