#!/bin/sh
# rss-plot.sh RECORDER_LOG > soak-rss.svg
# Read-only. Draws each process's RSS (VmRSS, kB) from plant-soak-recorder
# event=proc lines as a step line over hours since the recorder's start.
# Light and soil are drawn as one line ONLY if their RSS is identical at
# every sample (the script exits 1 otherwise). The data label (LIVE,
# SIMULATED, MIXED, UNLABELED) of the lines used goes into the figure.
# The figure's text (title, description, end labels) and its axes are
# written for the Dec 4-6 soak: the script exits 1, printing nothing, if
# the data do not match that text or do not fit the axes.
set -eu
log=$1
export LC_ALL=C
[ -r "$log" ] || { echo "rss-plot: cannot read $log" >&2; exit 1; }
awk '
# px: the x pixel of an hour since the recorder started.
function px(h) { return L + (h / XMAX) * PW }
# py: the y pixel of an RSS value in kB.
function py(kb) { return T + (YMAX - kb) / (YMAX - YMIN) * PH }
# addpt: extends series s to hour h; a changed value adds a step.
# It also keeps each series min/max for the text check in END.
function addpt(s, h, kb) {
    if (!(s in lo) || kb + 0 < lo[s]) lo[s] = kb + 0
    if (!(s in hi) || kb + 0 > hi[s]) hi[s] = kb + 0
    if (!(s in path)) { path[s] = sprintf("M%.1f %.1f", px(h), py(kb)) }
    else if (kb != lastkb[s]) { path[s] = path[s] sprintf(" H%.1f V%.1f", px(h), py(kb)) }
    lastkb[s] = kb; lasth[s] = h
}
BEGIN { L = 64; R = 214; T = 44; B = 52; W = 760; H = 330; PW = W - L - R; PH = H - T - B
        XMAX = 51; YMIN = 1400; YMAX = 1560 }
$3 == "event=start" { for (i = 4; i <= NF; i++) { split($i, kv, "="); if (kv[1] == "mono_ns") t0 = kv[2] } }
$3 == "event=proc" {
    if ($1 == "LIVE") live++; else if ($1 == "SIMULATED") sim++; else unl++
    split("", v)   # clear: a missing field must not reuse a value from the previous line
    for (i = 4; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
    if (v["rss_kb"] !~ /^[0-9]+$/ || v["sample"] !~ /^[0-9]+$/ ||
        v["mono_ns"] !~ /^[0-9]+$/ || v["role"] == "") { bad++; next }
    h = (v["mono_ns"] - t0) / 3.6e12
    if (v["role"] == "light" || v["role"] == "soil") cap[v["sample"], v["role"]] = v["rss_kb"]
    if (v["role"] == "hub") addpt("hub", h, v["rss_kb"])
    else if (v["role"] == "supervisor") addpt("sup", h, v["rss_kb"])
    else if (v["role"] == "soil") { addpt("cap", h, v["rss_kb"]); soilh[v["sample"]] = h }
    if (v["role"] == "light" && v["pid"] != firstlight) { if (firstlight == "") firstlight = v["pid"]; else if (!restart_h) restart_h = h }
    if (v["sample"] > maxs) maxs = v["sample"]
}
END {
    if (bad) { print bad " unreadable proc lines" > "/dev/stderr"; exit 1 }
    for (s = 1; s <= maxs; s++)
        if (cap[s, "light"] != cap[s, "soil"]) { print "light and soil RSS differ at sample " s > "/dev/stderr"; exit 1 }
    # The fixed text below must hold for these data (see the header).
    maxh = 0
    for (s in lasth) if (lasth[s] > maxh) maxh = lasth[s]
    if (lo["cap"] != 1540 || hi["cap"] != 1540 || lo["hub"] != 1484 || hi["hub"] != 1484 ||
        lo["sup"] != 1456 || hi["sup"] != 1460 || restart_h <= 0 || maxh > XMAX ||
        sprintf("%.1f", maxh) != "50.3") {
        print "rss-plot: the data do not match the figure text (written for the Dec 4-6 soak)" > "/dev/stderr"
        exit 1
    }
    label = (live > 0 && sim > 0) ? "MIXED" : sim > 0 ? "SIMULATED" : (live > 0 && unl == 0) ? "LIVE" : "UNLABELED"
    for (s in lasth) path[s] = path[s] sprintf(" H%.1f", px(lasth[s]))
    printf "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" width=\"%d\" height=\"%d\" role=\"img\" aria-labelledby=\"t d\">\n", W, H, W, H
    printf "<title id=\"t\">%s: resident memory (RSS) of each process during the 50-hour soak</title>\n", label
    printf "<desc id=\"d\">Step lines, hours 0 to 50.3. Capture processes (light and soil, identical) 1540 kB throughout; hub 1484 kB throughout; supervisor 1456 kB, then 1460 kB from the light capture restart at hour %.1f. The y-axis starts at 1400 kB.</desc>\n", restart_h
    print "<style>"
    print ".bg{fill:#ffffff}.tx{fill:#191919;font:13px -apple-system,Segoe UI,Helvetica,Arial,sans-serif}.t2{fill:#666666;font:12px -apple-system,Segoe UI,Helvetica,Arial,sans-serif}"
    print ".grid{stroke:#e6e6e6;stroke-width:1}.ref{stroke:#9c9c9c;stroke-width:1;stroke-dasharray:4 4}"
    print ".s1{stroke:#257de0}.s2{stroke:#f47230}.s3{stroke:#00b894}.f1{fill:#257de0}.f2{fill:#f47230}.f3{fill:#00b894}"
    print "@media (prefers-color-scheme: dark){.bg{fill:#191919}.tx{fill:#efefef}.t2{fill:#9c9c9c}.grid{stroke:#333333}.ref{stroke:#666666}"
    print ".s1{stroke:#338ced}.s2{stroke:#e76624}.s3{stroke:#00a888}.f1{fill:#338ced}.f2{fill:#e76624}.f3{fill:#00a888}}"
    print "</style>"
    printf "<rect class=\"bg\" width=\"%d\" height=\"%d\"/>\n", W, H
    # legend row
    printf "<text class=\"tx\" x=\"%d\" y=\"20\">%s soak, Dec 4-6, 2026: RSS (kB)</text>\n", L, label
    lx = L + 300
    printf "<rect class=\"f2\" x=\"%d\" y=\"12\" width=\"12\" height=\"3\" rx=\"1\"/><text class=\"t2\" x=\"%d\" y=\"18\">captures</text>\n", lx, lx + 16
    printf "<rect class=\"f1\" x=\"%d\" y=\"12\" width=\"12\" height=\"3\" rx=\"1\"/><text class=\"t2\" x=\"%d\" y=\"18\">hub</text>\n", lx + 88, lx + 104
    printf "<rect class=\"f3\" x=\"%d\" y=\"12\" width=\"12\" height=\"3\" rx=\"1\"/><text class=\"t2\" x=\"%d\" y=\"18\">supervisor</text>\n", lx + 146, lx + 162
    # y grid and labels
    for (kb = YMIN; kb <= YMAX; kb += 40) {
        printf "<line class=\"grid\" x1=\"%d\" x2=\"%d\" y1=\"%.1f\" y2=\"%.1f\"/>\n", L, L + PW, py(kb), py(kb)
        printf "<text class=\"t2\" x=\"%d\" y=\"%.1f\" text-anchor=\"end\">%s</text>\n", L - 8, py(kb) + 4, (kb == 1400 ? "1,400" : sprintf("1,%03d", kb - 1000))
    }
    # x labels
    for (hh = 0; hh <= 48; hh += 12)
        printf "<text class=\"t2\" x=\"%.1f\" y=\"%d\" text-anchor=\"middle\">%d h</text>\n", px(hh), T + PH + 18, hh
    printf "<text class=\"t2\" x=\"%.1f\" y=\"%d\" text-anchor=\"middle\">hours since the recorder started (y-axis starts at 1,400 kB)</text>\n", L + PW / 2, H - 10
    # reference lines: 48-hour window end, light capture restart
    printf "<line class=\"ref\" x1=\"%.1f\" x2=\"%.1f\" y1=\"%d\" y2=\"%d\"/>\n", px(48), px(48), T, T + PH
    printf "<text class=\"t2\" x=\"%.1f\" y=\"%d\" text-anchor=\"end\">48 h window ends</text>\n", px(48) - 4, T + PH - 8
    printf "<line class=\"ref\" x1=\"%.1f\" x2=\"%.1f\" y1=\"%d\" y2=\"%d\"/>\n", px(restart_h), px(restart_h), T, T + PH
    printf "<text class=\"t2\" x=\"%.1f\" y=\"%d\">light kill -9</text>\n", px(restart_h) + 4, T + 12
    # series (2px lines)
    printf "<path class=\"s2\" d=\"%s\" fill=\"none\" stroke-width=\"2\"/>\n", path["cap"]
    printf "<path class=\"s1\" d=\"%s\" fill=\"none\" stroke-width=\"2\"/>\n", path["hub"]
    printf "<path class=\"s3\" d=\"%s\" fill=\"none\" stroke-width=\"2\"/>\n", path["sup"]
    # direct labels at the right end
    rx = L + PW + 8
    printf "<text class=\"tx\" x=\"%d\" y=\"%.1f\">captures 1,540 kB</text>\n", rx, py(1540) + 4
    printf "<text class=\"tx\" x=\"%d\" y=\"%.1f\">hub 1,484 kB</text>\n", rx, py(1484) + 4
    printf "<text class=\"tx\" x=\"%d\" y=\"%.1f\">supervisor 1,456-1,460 kB</text>\n", rx, py(1458) + 8
    print "</svg>"
}' "$log"
