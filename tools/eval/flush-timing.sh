#!/bin/sh
# flush-timing.sh HUB_LOG
# Read-only. For each store_sync line with reason=age (a batch flushed by
# the 59 s timer, HUB_FLUSH_AGE_NS), prints the distribution of
#   store_sync mono_ns - accepted mono_ns of the batch's first record - 59 s
# The first record's accepted time is when the batch's age started; the
# store_sync time is read right after fdatasync returned. The result spans
# the hub's wake-up, any socket reads in that loop pass, write() and
# fdatasync(): an upper bound on write + fdatasync, which are not timed
# separately. Percentiles: nearest rank. Output lines carry the data label.
set -eu
log=$1
export LC_ALL=C
[ -r "$log" ] || { echo "flush-timing: cannot read $log" >&2; exit 1; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/flush-timing.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
# The first awk writes the values to a file, not a pipe, so that set -e
# stops the script if it fails; its stderr carries the label lines.
awk '
    $3 == "event=accepted" {
        m = ""; s = ""
        for (i = 4; i <= NF; i++) { split($i, kv, "=")
            if (kv[1] == "mono_ns") m = kv[2]; else if (kv[1] == "sequence") s = kv[2] }
        acc[s] = m; lab[s] = $1
    }
    $3 == "event=store_sync" {
        m = ""; f = ""; r = ""
        for (i = 4; i <= NF; i++) { split($i, kv, "=")
            if (kv[1] == "mono_ns") m = kv[2]; else if (kv[1] == "first_sequence") f = kv[2]
            else if (kv[1] == "reason") r = kv[2] }
        if (r != "age") next
        if (!(f in acc) || m !~ /^[0-9]+$/) { missing++; next }
        if ($1 == "LIVE" && lab[f] == "LIVE") live++; else if ($1 == "SIMULATED" || lab[f] == "SIMULATED") sim++; else unl++
        print m - acc[f] - 59000000000
    }
    END {
        label = (live > 0 && sim > 0) ? "MIXED" : sim > 0 ? "SIMULATED" : (live > 0 && unl == 0) ? "LIVE" : "UNLABELED"
        print label > "/dev/stderr"
        if (missing) printf "%s batches_without_accept_line=%d\n", label, missing > "/dev/stderr"
    }' "$log" > "$tmp/values" 2> "$tmp/label"
sort -n "$tmp/values" | awk -v lf="$tmp/label" '
    { v[NR] = $1; if ($1 < 0) neg++ }
    END {
        getline label < lf
        n = NR
        if (n == 0) printf "%s age_flush_excess_ns n=0\n", label
        else printf "%s age_flush_excess_ns n=%d min=%d p50=%d p95=%d p99=%d max=%d negative=%d\n",
            label, n, v[1], v[int((50 * n + 99) / 100)], v[int((95 * n + 99) / 100)],
            v[int((99 * n + 99) / 100)], v[n], neg + 0
        while ((getline line < lf) > 0) print line
    }'
