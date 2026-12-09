#!/bin/bash
# b1-precheck.sh: read-only pre-checks for the loaded CPU test.
# Prints OK/FAIL per check; exits 0 only if every check passes.
# Step 1 of the loaded-test procedure (tools/eval/README.md). Run on the
# Pi as the product user, detached as the README shows.
# Side effects: writes no files (reads systemctl, pgrep, git, df, /proc,
# verifies the soak manifest, and probes bus 1 with i2cdetect -y 1). The
# expected HEAD below is the v0.1.0 build the test used; update it for a
# rerun on another build.
set -u
unit=plant-monitor@plantmonitor.service
B=$HOME/plant-monitor/build
M=$HOME/plant-monitor-evidence/manifest-soak-20261204-173359.sha256
bad=0

# check NAME EXPECTED ACTUAL: compare and record a failure.
check() {
    if [ "$2" = "$3" ]; then
        echo "OK   $1: [$3]"
    else
        echo "FAIL $1: expected [$2] got [$3]"
        bad=1
    fi
}

check unit_active inactive "$(systemctl is-active "$unit" 2>&1)"
check unit_enabled disabled "$(systemctl is-enabled "$unit" 2>&1)"
check plant_processes none "$(pgrep -a plant- || echo none)"
check yes_processes none "$(pgrep -a -x yes || echo none)"
check vmstat_processes none "$(pgrep -a -x vmstat || echo none)"
check head c38b0963c6d65c47b32dc7e13d26e70ff9294bd9 \
    "$(git -C "$HOME/plant-monitor" rev-parse HEAD 2>&1)"
check worktree_clean "" "$(git -C "$HOME/plant-monitor" status --porcelain 2>&1)"
for p in plant-supervisor plant-hub plant-capture plant-soak-recorder plant-soak-report; do
    check "executable_$p" yes "$([ -x "$B/$p" ] && echo yes || echo no)"
done
check i2c_bus1_addresses "23 36" "$(/usr/sbin/i2cdetect -y 1 2>&1 |
    awk 'NR > 1 { for (i = 2; i <= NF; i++) if ($i != "--") printf "%s%s", (n++ ? " " : ""), $i }')"
check timeout_installed yes "$(command -v timeout >/dev/null && echo yes || echo no)"
check vmstat_installed yes "$(command -v vmstat >/dev/null && echo yes || echo no)"
free_kb=$(df -Pk "$HOME" | awk 'NR == 2 { print $4 }')
check free_space_over_200MB yes "$([ "${free_kb:-0}" -gt 204800 ] && echo yes || echo no)"
echo "     free_kb=$free_kb"
check nproc 4 "$(nproc)"
check load1_below_0.5 yes "$(awk '{ print ($1 < 0.5) ? "yes" : "no" }' /proc/loadavg)"
echo "     loadavg=$(cat /proc/loadavg)"
check soak_manifest_ok_entries 10 "$(sha256sum -c "$M" 2>&1 | grep -c ': OK$')"
check soak_manifest_failures 0 "$(sha256sum -c "$M" 2>&1 | grep -vc ': OK$')"
check existing_loadtest_folders none "$(ls -d "$HOME"/loadtest-* 2>/dev/null || echo none)"

if [ "$bad" -eq 0 ]; then
    echo "PRECHECK PASS"
    exit 0
fi
echo "PRECHECK FAIL"
exit 1
