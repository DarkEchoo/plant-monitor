#!/bin/bash
# sandbox_check.sh: run the REAL exporter and an attack probe under the
# sandbox of deploy/cockpit/plant-monitor-view@.service, against a stand-in
# product (a 0700 folder with logs, lock files and a listening hub.sock held
# by a process of the same user). The real product and /var/lib/plant-monitor
# are never touched.
#
# The sandbox settings are applied from temporary UNIT FILES generated from
# the deployed unit, not from `systemd-run -p`: some unit-file syntax (for
# example RestrictAddressFamilies=none) is not accepted as a transient
# property, and a test must apply exactly what the unit file says. Each
# generated unit is checked with `systemd-analyze verify` (any message that
# names it fails the check), installed, loaded with one daemon-reload, run
# once (Type=oneshot), then stopped and removed.
#
#   MODE=user   (default) systemd --user, no root; units go in
#               $XDG_RUNTIME_DIR/systemd/user. Settings only a system
#               manager can apply (capability sets) are LISTED as not
#               tested here, never silently dropped.
#   MODE=system needs sudo: units go in /run/systemd/system (runtime only,
#               gone at reboot) with User=/Group= of the caller, i.e. the
#               deployed shape. Nothing is skipped. Use this on the Pi.
#
# STORAGE_DUMP=/path picks the storage-dump binary the exporter runs
# (default: this checkout's build/storage-dump). On the Pi, set it to the
# binary the installed unit uses, so its exact output format is checked.
#
# Exit 0 only if: every generated unit verifies cleanly; the address-family
# layer alone blocks every family with EAFNOSUPPORT; every "deny:" probe is
# BLOCKED and every "need:" probe ALLOWED; the exporter exits 0 and writes a
# valid snapshot with storage-dump run inside the sandbox; the stand-in
# product's files are unchanged and its socket received nothing.
set -u
MODE=${MODE:-user}
case "$MODE" in user|system) ;; *) echo "MODE must be user or system" >&2; exit 2 ;; esac
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
UNIT=$ROOT/deploy/cockpit/plant-monitor-view@.service
EXPORTER=$ROOT/interface/exporter/plant_monitor_view.py
PROBE=$ROOT/tests/interface/sandbox_probe.py
AFPROBE=$ROOT/tests/interface/af_probe.py
FIXTURE=$ROOT/tests/interface/fixtures/live-soak-lines.txt
PROBE_CHECKS=15
STORAGE_DUMP=${STORAGE_DUMP:-$ROOT/build/storage-dump}
[ -x "$STORAGE_DUMP" ] || { echo "FAIL: storage-dump not executable: $STORAGE_DUMP" >&2; exit 1; }

# Where the temporary units go, and how to manage them.
N="pm-sandbox-check-$$"
if [ "$MODE" = user ]; then
    : "${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is empty or unset}"
    [ -d "$XDG_RUNTIME_DIR" ] && [ "$(stat -c %u -- "$XDG_RUNTIME_DIR")" = "$(id -u)" ] &&
        [ "$(stat -c %a -- "$XDG_RUNTIME_DIR")" = 700 ] ||
        { echo "FAIL: $XDG_RUNTIME_DIR is not a 0700 directory owned by uid $(id -u)" >&2; exit 1; }
    UDIR=$XDG_RUNTIME_DIR/systemd/user
    SC=(systemctl --user); SA=(systemd-analyze --user); AS=()
    SKIP_RE='^(CapabilityBoundingSet|AmbientCapabilities)='
else
    sudo -v || { echo "FAIL: sudo is needed for MODE=system" >&2; exit 1; }
    UDIR=/run/systemd/system
    SC=(sudo systemctl); SA=(systemd-analyze); AS=(sudo)
    SKIP_RE='^$'
fi
# safe_path: refuse a path that a generated unit line or sed would
# misread (whitespace, %, $, quotes, backslash, &, #, ;).
safe_path() {
    case "$1" in *[[:space:]%\$\"\'\\\&#\;]*) return 1 ;; esac
}
safe_path "$HOME/pm-sandbox-check.XXXXXX" || { echo "FAIL: unsafe HOME path: $HOME" >&2; exit 1; }
safe_path "$STORAGE_DUMP" || { echo "FAIL: unsafe STORAGE_DUMP path: $STORAGE_DUMP" >&2; exit 1; }
safe_path "$ROOT" || { echo "FAIL: unsafe checkout path: $ROOT" >&2; exit 1; }
T=$(mktemp -d "$HOME/pm-sandbox-check.XXXXXX") || exit 1
P=$T/product; OUT=$T/out
CREATED_DIRS=()   # unit folders this run created, deepest last
UNITS=()

# cleanup: remove only the units this run installed (each must match
# $UDIR/$N-*.service), stop the stand-in product, delete the temp folder.
# A run killed with SIGKILL cannot clean up: remove any left-over
# $UDIR/pm-sandbox-check-<pid>-*.service by hand, then daemon-reload.
cleanup() {
    trap '' INT TERM HUP            # a second Ctrl-C must not cut cleanup short
    local u i
    for u in "${UNITS[@]}"; do      # stop first: an interrupted start keeps running
        case "$u" in "${UDIR:?}/${N:?}-"*.service) "${SC[@]}" stop -- "$(basename -- "$u")" 2>/dev/null ;; esac
    done
    for u in "${UNITS[@]}"; do
        case "$u" in "${UDIR:?}/${N:?}-"*.service) "${AS[@]}" rm -f -- "$u" ;; esac
    done
    if [ "${#UNITS[@]}" -gt 0 ]; then
        "${SC[@]}" daemon-reload
        for u in "${UNITS[@]}"; do "${SC[@]}" reset-failed -- "$(basename -- "$u")" 2>/dev/null; done
    fi
    for ((i = ${#CREATED_DIRS[@]} - 1; i >= 0; i--)); do
        "${AS[@]}" rmdir -- "${CREATED_DIRS[i]:?}" 2>/dev/null
    done
    [ -n "${HOLDER:-}" ] && kill "$HOLDER" 2>/dev/null
    wait 2>/dev/null
    rm -rf -- "${T:?}"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

echo "== mode=$MODE, systemd $(systemctl --version | head -1 | cut -d' ' -f2)"
echo "== storage-dump: $STORAGE_DUMP"
echo "   sha256 $(sha256sum < "$STORAGE_DUMP" | cut -d' ' -f1), $(stat -c '%s bytes, modified %y' "$STORAGE_DUMP")"

mkdir -p "$P/run" "$P/data" "$OUT" "$T/home/soak-x"
grep -v '^#' "$FIXTURE" | grep 'process=supervisor' > "$P/run/supervisor.log"
grep -v '^#' "$FIXTURE" | grep 'proc=hub' > "$P/run/hub.log"
grep -v '^#' "$FIXTURE" | grep 'sensor=light' > "$P/run/light.log"
: > "$P/run/victim.txt"; : > "$P/run/supervisor.lock"; : > "$P/data/hub.lock"
: > "$P/data/plant-0000000000000001.log"
chmod 700 "$P" "$P/run" "$P/data"; chmod 600 "$P"/run/* "$P"/data/*
chmod 755 "$T" "$T/home"; chmod 777 "$OUT"
cp "$PROBE" "$AFPROBE" "$EXPORTER" "$T/"; chmod 644 "$T"/*.py

# The stand-in product: holds hub.sock (0600) and records what it receives.
python3 -I -c '
import os,socket,sys,time
os.umask(0o077); s=socket.socket(socket.AF_UNIX); s.bind(sys.argv[1]); s.listen(4); s.settimeout(1)
end=time.time()+300
while time.time()<end:
    try: c,_=s.accept(); print("RECEIVED",c.recv(64),flush=True); c.close()
    except socket.timeout: pass
' "$P/data/hub.sock" > "$T/product.out" 2>&1 &
HOLDER=$!
for _ in $(seq 20); do [ -S "$P/data/hub.sock" ] && break; sleep 0.1; done
# state: hashes and modes of every stand-in product file.
state() { (cd "$P" && find . -type f -exec sha256sum {} + | sort; find . -printf '%m %p\n' | sort); }
BEFORE=$(state)

# The deployed unit's [Service] sandbox settings, product paths pointed at
# the stand-in. Process, identity and output keys are set per test unit.
SANDBOX=$(sed -n '/^\[Service\]/,/^\[/p' "$UNIT" | grep -E '^[A-Z][A-Za-z]+=' |
    grep -v -E '^(ExecStart|User|Group|Type|Restart|RestartSec|RestartPreventExitStatus|TimeoutStopSec|RuntimeDirectory|RuntimeDirectoryMode)=' |
    sed "s#/var/lib/plant-monitor#$P#g")
SKIPPED=$(printf '%s\n' "$SANDBOX" | grep -E "$SKIP_RE" | grep -v '^$')
SANDBOX=$(printf '%s\n' "$SANDBOX" | grep -v -E "$SKIP_RE")
AF_ONLY=$(printf '%s\n' "$SANDBOX" | grep -E '^(RestrictAddressFamilies|SystemCallArchitectures)=')
echo "== $(printf '%s\n' "$SANDBOX" | grep -c .) unit settings applied from the unit file"
if [ -n "$SKIPPED" ]; then
    echo "== NOT TESTED in MODE=$MODE (a user manager cannot apply them; MODE=system tests them):"
    printf '%s\n' "$SKIPPED" | sed 's/^/   /'
fi

fail=0
# prepare_unit NAME SETTINGS EXEC...: write one test unit in $T, check it
# with systemd-analyze verify, and install it. Only messages naming this
# unit fail the check: verify also loads default dependencies, and
# warnings about unrelated units on the machine are shown, not counted.
prepare_unit() {
    local name=$1 settings=$2; shift 2
    local unit="$N-$name.service" src="$T/$N-$name.service" msgs mine d
    {
        echo "[Unit]"
        echo "Description=plant-monitor sandbox check ($name), temporary"
        echo "[Service]"
        echo "Type=oneshot"
        if [ "$MODE" = system ]; then echo "User=$(id -un)"; echo "Group=$(id -gn)"; fi
        printf '%s\n' "$settings"
        echo "ReadWritePaths=$OUT"
        echo "TimeoutStartSec=90"
        echo "ExecStart=$*"
        echo "StandardOutput=truncate:$OUT/$name.out"
        echo "StandardError=inherit"
    } > "$src"
    : > "$OUT/$name.out"; chmod 666 "$OUT/$name.out"   # opened by the manager, read by us
    msgs=$("${SA[@]}" verify -- "$src" 2>&1)
    mine=$(printf '%s\n' "$msgs" | grep -F -e "$unit" -e "$src")
    if [ -n "$mine" ]; then
        echo "FAIL: systemd-analyze verify reported for $unit:"; printf '%s\n' "$mine" | sed 's/^/   /'; fail=1
    fi
    if [ -n "$msgs" ] && [ "$msgs" != "$mine" ]; then
        echo "   (verify warnings about other units, not counted:)"
        printf '%s\n' "$msgs" | grep -v -F -e "$unit" -e "$src" | sed 's/^/     /'
    fi
    for d in "$(dirname -- "$UDIR")" "$UDIR"; do
        if [ ! -d "$d" ]; then "${AS[@]}" mkdir -- "$d" && CREATED_DIRS+=("$d"); fi
    done
    UNITS+=("$UDIR/$unit")
    "${AS[@]}" install -m 0644 -- "$src" "$UDIR/$unit" || { echo "FAIL: cannot install $UDIR/$unit"; fail=1; }
}

# run_unit NAME: start one installed oneshot unit; sets RUN_RESULT/RUN_STATUS.
run_unit() {
    local unit="$N-$1.service"
    RUN_RESULT=none; RUN_STATUS=none
    if [ "$("${SC[@]}" show -P LoadState -- "$unit")" != loaded ]; then
        echo "FAIL: $unit is not loaded"; fail=1; return 1
    fi
    "${SC[@]}" start -- "$unit"
    RUN_RESULT=$("${SC[@]}" show -P Result -- "$unit")
    RUN_STATUS=$("${SC[@]}" show -P ExecMainStatus -- "$unit")
    echo "   $1: Result=$RUN_RESULT ExecMainStatus=$RUN_STATUS"
}

prepare_unit af "$AF_ONLY" /usr/bin/python3 -I "$T/af_probe.py"
prepare_unit exporter "$SANDBOX" /usr/bin/python3 -I "$T/plant_monitor_view.py" --run-dir "$P/run" \
    --data-dir "$P/data" --home "$T/home" --out "$OUT/snapshot.json" --storage-dump "$STORAGE_DUMP" \
    --service-unit plant-monitor@test.service --once
prepare_unit probe "$SANDBOX" /usr/bin/python3 -I "$T/sandbox_probe.py" "$P" "$OUT" "$HOLDER"
"${SC[@]}" daemon-reload      # one reload for the three new units

echo "== layer check: RestrictAddressFamilies= alone (expect EAFNOSUPPORT)"
run_unit af
cat -- "$OUT/af.out"
[ "$(grep -c '^deny:af_.* BLOCKED errno=97 ' "$OUT/af.out")" -eq 4 ] ||
    { echo "FAIL: RestrictAddressFamilies= is not in force (need 4 x errno=97)"; fail=1; }

echo "== exporter under the full sandbox (one tick)"
run_unit exporter
cat -- "$OUT/exporter.out"
[ "$RUN_RESULT" = success ] && [ "$RUN_STATUS" = 0 ] || { echo "FAIL: exporter Result=$RUN_RESULT status=$RUN_STATUS"; fail=1; }

echo "== attack probe under the full sandbox"
run_unit probe
cat -- "$OUT/probe.out"
[ "$RUN_RESULT" = success ] && [ "$RUN_STATUS" = 0 ] || { echo "FAIL: probe Result=$RUN_RESULT status=$RUN_STATUS"; fail=1; }
grep -q '^deny:.* ALLOWED' "$OUT/probe.out" && { echo "FAIL: a forbidden action was allowed"; fail=1; }
grep -q '^need:.* BLOCKED' "$OUT/probe.out" && { echo "FAIL: a needed action was blocked"; fail=1; }
[ "$(grep -c -E '^(deny|need):' "$OUT/probe.out")" -eq "$PROBE_CHECKS" ] || { echo "FAIL: probe did not run all $PROBE_CHECKS checks"; fail=1; }
python3 -I -c 'import json,sys; s=json.load(open(sys.argv[1])); assert s["label"]=="LIVE" and s["logs"]["light"]["state"]["sample"]["seq"]==2, s["label"]; f=s["storage"]["files"][0]; assert f["summary"]["label"]=="NO_RECORDS" and f["exit_status"]==1, f  # storage-dump really ran inside the sandbox' "$OUT/snapshot.json" \
    || { echo "FAIL: snapshot missing or wrong"; fail=1; }
[ "$(state)" = "$BEFORE" ] || { echo "FAIL: the stand-in product's files changed"; fail=1; }
[ -s "$T/product.out" ] && { echo "FAIL: the stand-in product received data:"; cat "$T/product.out"; fail=1; }
if [ "$fail" -eq 0 ]; then
    if [ -n "$SKIPPED" ]; then echo "sandbox_check: OK (mode=$MODE; settings listed as NOT TESTED need MODE=system)"
    else echo "sandbox_check: OK (mode=$MODE; every unit setting applied)"; fi
fi
exit "$fail"
