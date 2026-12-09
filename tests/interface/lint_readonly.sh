#!/bin/sh
# lint_readonly.sh: fail if the Cockpit page or the exporter contains code
# that could change, control or signal the product. The systemd sandbox
# enforces this at run time; this catches it before review.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PAGE=$ROOT/interface/cockpit/plant-monitor
EXP=$ROOT/interface/exporter/plant_monitor_view.py
fail=0

# check: report every line of FILES matching the extended regex PATTERN.
check() {
    what=$1; pattern=$2; shift 2
    if grep -n -E "$pattern" "$@"; then
        echo "lint_readonly: FAIL: $what" >&2
        fail=1
    fi
}

# Page: no processes, no admin access, no writes, no raw channels, no HTML
# from data, and D-Bus only for Properties.Get/GetAll.
check "page starts a process" 'cockpit\.(spawn|script)\b|\bspawn\(' "$PAGE"/*.js
check "page asks for administrative access" 'superuser' "$PAGE"/*.js "$PAGE"/manifest.json
check "page writes a file" '\.(replace|modify)\(' "$PAGE"/*.js
check "page opens a raw channel or HTTP client" 'cockpit\.(channel|http|socket)\b' "$PAGE"/*.js
check "page renders data as HTML" 'innerHTML|outerHTML|insertAdjacentHTML|document\.write|\beval\(|new Function' "$PAGE"/*.js "$PAGE"/*.html
check "page has inline script or style" '<script>|<style>| on[a-z]+="| style="' "$PAGE"/*.html
if grep -n -E '\.call\(' "$PAGE"/*.js | grep -v -E '"org\.freedesktop\.DBus\.Properties", "GetAll?"'; then
    echo "lint_readonly: FAIL: page makes a D-Bus call other than Properties.Get/GetAll" >&2
    fail=1
fi

# Exporter: no signals, sockets, locks, shells or raw syscalls, and every
# write is the snapshot's (marked OUTPUT-ONLY).
check "exporter signals a process" 'os\.(kill|killpg)|signal\.(pthread_kill|raise_signal)|\.(kill|terminate|send_signal)\(' "$EXP"
check "exporter uses sockets, locks or raw syscalls" '^\s*import\s+(socket|fcntl|ctypes|mmap)|^\s*from\s+(socket|fcntl|ctypes)' "$EXP"
check "exporter runs a shell" 'shell\s*=\s*True|os\.system|os\.popen' "$EXP"
if grep -n -E 'O_WRONLY|O_RDWR|O_APPEND|os\.(replace|rename|remove|unlink|chmod|chown|truncate|mkdir|makedirs)\(|open\([^)]*["'"'"'][wax+]' "$EXP" | grep -v 'OUTPUT-ONLY'; then
    echo "lint_readonly: FAIL: exporter writes outside write_snapshot" >&2
    fail=1
fi

[ "$fail" -eq 0 ] && echo "lint_readonly: OK (page and exporter are read-only)"
exit "$fail"
