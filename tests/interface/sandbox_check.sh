#!/bin/bash
# sandbox_check.sh: run the REAL exporter and an attack probe under the
# sandbox settings of deploy/cockpit/plant-monitor-view@.service, against a
# stand-in product (a 0700 folder with logs, lock files and a listening
# hub.sock held by a process of the same user). Nothing outside a new
# mktemp folder is touched; transient units disappear when they exit.
#
#   MODE=user   (default) systemd --user transient units, no root. User
#               units run in a user namespace, and a few settings that need
#               the system manager are refused there: they are LISTED, not
#               silently dropped.
#   MODE=system needs sudo: a transient SYSTEM unit with User= set to the
#               caller, i.e. exactly the deployed shape. Use this on the Pi.
#
# STORAGE_DUMP=/path picks the storage-dump binary the exporter runs
# (default: this checkout's build/storage-dump). On the Pi, set it to the
# binary the installed unit uses, so its exact output format is checked.
#
# Exit 0 only if every "deny:" check is BLOCKED, every "need:" check is
# ALLOWED, the exporter wrote a valid snapshot and exited 0, and the
# stand-in product's files are unchanged.
set -u
MODE=${MODE:-user}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
UNIT=$ROOT/deploy/cockpit/plant-monitor-view@.service
EXPORTER=$ROOT/interface/exporter/plant_monitor_view.py
PROBE=$ROOT/tests/interface/sandbox_probe.py
FIXTURE=$ROOT/tests/interface/fixtures/live-soak-lines.txt
STORAGE_DUMP=${STORAGE_DUMP:-$ROOT/build/storage-dump}
[ -x "$STORAGE_DUMP" ] || { echo "FAIL: storage-dump not executable: $STORAGE_DUMP" >&2; exit 1; }
echo "== storage-dump: $STORAGE_DUMP"
echo "   sha256 $(sha256sum < "$STORAGE_DUMP" | cut -d' ' -f1), $(stat -c '%s bytes, modified %y' "$STORAGE_DUMP")"
T=$(mktemp -d "$HOME/pm-sandbox-check.XXXXXX")
P=$T/product; OUT=$T/out
# cleanup: stop the stand-in product and remove the temporary folder.
cleanup() { [ -n "${HOLDER:-}" ] && kill "$HOLDER" 2>/dev/null; wait 2>/dev/null; rm -rf "$T"; }
trap cleanup EXIT

mkdir -p "$P/run" "$P/data" "$OUT" "$T/home/soak-x"
grep -v '^#' "$FIXTURE" | grep 'process=supervisor' > "$P/run/supervisor.log"
grep -v '^#' "$FIXTURE" | grep 'proc=hub' > "$P/run/hub.log"
grep -v '^#' "$FIXTURE" | grep 'sensor=light' > "$P/run/light.log"
: > "$P/run/victim.txt"; : > "$P/run/supervisor.lock"; : > "$P/data/hub.lock"
: > "$P/data/plant-0000000000000001.log"
chmod 700 "$P" "$P/run" "$P/data"; chmod 600 "$P"/run/* "$P"/data/*
chmod 755 "$T" "$T/home"; chmod 777 "$OUT"
cp "$PROBE" "$EXPORTER" "$T/"; chmod 644 "$T"/*.py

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

# Sandbox properties from the unit's [Service] section, with the product
# paths pointed at the stand-in. Process, identity and output-folder keys
# are set by this script instead.
mapfile -t PROPS < <(sed -n '/^\[Service\]/,/^\[/p' "$UNIT" | grep -E '^[A-Z][A-Za-z]+=' |
    grep -v -E '^(ExecStart|User|Group|Type|Restart|RestartSec|RestartPreventExitStatus|TimeoutStopSec|RuntimeDirectory|RuntimeDirectoryMode)=' |
    sed "s#/var/lib/plant-monitor#$P#g")
PROPS+=("ReadWritePaths=$OUT")

RUN=(systemd-run --user)
[ "$MODE" = system ] && RUN=(sudo systemd-run -p "User=$(id -un)" -p "Group=$(id -gn)")
ACCEPTED=(); REFUSED=()
for p in "${PROPS[@]}"; do
    if "${RUN[@]}" --wait --quiet --collect -p "$p" /bin/true >/dev/null 2>&1; then
        ACCEPTED+=(-p "$p")
    else
        REFUSED+=("$p")
    fi
done
echo "== mode=$MODE: ${#PROPS[@]} unit settings, ${#REFUSED[@]} refused by this manager:"
for p in "${REFUSED[@]}"; do echo "   REFUSED $p"; done

echo "== exporter under the sandbox (one tick)"
"${RUN[@]}" --wait --pipe --quiet --collect "${ACCEPTED[@]}" -p RuntimeMaxSec=60 \
    /usr/bin/python3 -I "$T/plant_monitor_view.py" --run-dir "$P/run" --data-dir "$P/data" \
    --home "$T/home" --out "$OUT/snapshot.json" --storage-dump "$STORAGE_DUMP" \
    --service-unit plant-monitor@test.service --once
EXPORT_RC=$?
echo "exporter exit=$EXPORT_RC"

echo "== attack probe under the same sandbox"
"${RUN[@]}" --wait --pipe --quiet --collect "${ACCEPTED[@]}" -p RuntimeMaxSec=60 \
    /usr/bin/python3 -I "$T/sandbox_probe.py" "$P" "$OUT" "$HOLDER" | tee "$T/probe.out"

fail=0
grep -q '^deny:.* ALLOWED' "$T/probe.out" && { echo "FAIL: a forbidden action was allowed"; fail=1; }
grep -q '^need:.* BLOCKED' "$T/probe.out" && { echo "FAIL: a needed action was blocked"; fail=1; }
[ "$(grep -c -E '^(deny|need):' "$T/probe.out")" -eq 14 ] || { echo "FAIL: probe did not run every check"; fail=1; }
[ "$EXPORT_RC" -eq 0 ] || { echo "FAIL: exporter exit $EXPORT_RC"; fail=1; }
python3 -I -c 'import json,sys; s=json.load(open(sys.argv[1])); assert s["label"]=="LIVE" and s["logs"]["light"]["state"]["sample"]["seq"]==2, s["label"]; f=s["storage"]["files"][0]; assert f["summary"]["label"]=="NO_RECORDS" and f["exit_status"]==1, f  # storage-dump really ran inside the sandbox' "$OUT/snapshot.json" \
    || { echo "FAIL: snapshot missing or wrong"; fail=1; }
[ "$(state)" = "$BEFORE" ] || { echo "FAIL: the stand-in product's files changed"; fail=1; }
[ -s "$T/product.out" ] && { echo "FAIL: the stand-in product received data:"; cat "$T/product.out"; fail=1; }
[ "$fail" -eq 0 ] && echo "sandbox_check: OK (mode=$MODE; refused settings listed above)"
exit "$fail"
