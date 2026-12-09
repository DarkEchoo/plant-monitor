#!/bin/sh
# cpu-window.sh RECORDER_LOG [FROM_MONO_NS TO_MONO_NS]
# Read-only. Per process instance (role, pid), from plant-soak-recorder's
# event=proc lines whose mono_ns is in [FROM, TO]:
#   cpu_ms delta between the first and last sample in the window,
#   elapsed seconds between them, CPU % of one core, RSS min/max, fds max.
# cpu_ms comes from utime+stime in 10 ms ticks, so short windows are coarse.
# Every result line starts with the data label of the lines it used:
# LIVE, SIMULATED, MIXED (both) or UNLABELED (CLAUDE.md: label all output).
set -eu
log=$1
from=${2:-0}
to=${3:-99999999999999999}
export LC_ALL=C
awk -v from="$from" -v to="$to" '
    $3 != "event=proc" { next }
    {
        mono = ""; role = ""; pid = ""; cpu = ""; rss = ""; fds = ""
        for (i = 4; i <= NF; i++) {
            split($i, kv, "=")
            if (kv[1] == "mono_ns") mono = kv[2]
            else if (kv[1] == "role") role = kv[2]
            else if (kv[1] == "pid") pid = kv[2]
            else if (kv[1] == "cpu_ms") cpu = kv[2]
            else if (kv[1] == "rss_kb") rss = kv[2]
            else if (kv[1] == "fds") fds = kv[2]
        }
        if (mono + 0 < from + 0 || mono + 0 > to + 0) next
        if (cpu !~ /^[0-9]+$/ || rss !~ /^[0-9]+$/) { bad[role]++; next }
        k = role " pid=" pid
        if (!(k in n)) { order[++nk] = k; c0[k] = cpu; m0[k] = mono; rmin[k] = rss }
        if ($1 == "LIVE") live[k]++
        else if ($1 == "SIMULATED") sim[k]++
        else unl[k]++
        n[k]++; c1[k] = cpu; m1[k] = mono
        if (rss + 0 < rmin[k] + 0) rmin[k] = rss
        if (rss + 0 > rmax[k] + 0) rmax[k] = rss
        if (fds + 0 > fmax[k] + 0) fmax[k] = fds
    }
    END {
        for (j = 1; j <= nk; j++) {
            k = order[j]
            lab = (live[k] > 0 && sim[k] > 0) ? "MIXED" : sim[k] > 0 ? "SIMULATED" : \
                  (live[k] > 0 && unl[k] == 0) ? "LIVE" : "UNLABELED"
            dt = (m1[k] - m0[k]) / 1e9
            dc = c1[k] - c0[k]
            printf "%s role=%s samples=%d elapsed_s=%.0f cpu_ms=%d cpu_pct=%s rss_kb_min=%d rss_kb_max=%d fds_max=%d\n",
                lab, k, n[k], dt, dc, (dt > 0 ? sprintf("%.4f", dc / 10 / dt) : "none"),
                rmin[k], rmax[k], fmax[k]
        }
        for (r in bad) printf "UNLABELED unreadable role=%s lines=%d\n", r, bad[r]
    }' "$log"
