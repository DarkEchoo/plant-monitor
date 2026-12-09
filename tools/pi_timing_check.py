"""pi_timing_check: read-only timing check of a running exporter unit.

Measures what Michael asked for before #41 merges:
  - start line to first heartbeat (must be under 60 s);
  - catch-up time on existing logs (first snapshot with no log catching up);
  - storage-dump duration (per file and per run);
  - the longest gap between snapshot seq changes, also while a dump runs
    (the page calls the exporter stale after 15 s);
  - storage-dump errors in ANY snapshot of the window, not only the last;
  - peak memory, measured without the kernel's memory cgroup controller
    (the project Pi boots with cgroup_disable=memory, so MemoryMax= is not
    enforced and MemoryPeak is unavailable there): the main process's
    VmHWM from /proc/<pid>/status plus the largest finished storage-dump
    (child_maxrss_kib in the exporter's heartbeat), compared with the
    unit's 64 MiB budget, and whether the budget is actually enforced;
  - that the product unit's enabled/active state did not change.

It starts, stops and writes nothing: start the exporter unit just before
running this (catch-up needs a unit started at most START_WINDOW_S ago).
Every check prints PASS, FAIL or NOT MEASURED. Exit status = the number of
FAIL plus NOT MEASURED lines: a check that could not be made is not a pass.

Run it as the product user (it owns the snapshot); not as root. Only the
journal read uses `sudo -n journalctl` (run `sudo -v` first), so no file
of this checkout ever runs as root.

Pi:  sudo -v && python3 -I tools/pi_timing_check.py \
         --unit plant-monitor-view@USER.service \
         --product-unit plant-monitor@USER.service
WSL: python3 -I tools/pi_timing_check.py --user --unit NAME \
         --snapshot PATH --product-unit NAME
"""
import os
import argparse
import json
import re
import subprocess
import sys
import time

HEARTBEAT_LIMIT_S = 60.0
MEMORY_BUDGET_KIB = 64 * 1024      # the unit's MemoryMax=64M, as a target
PAGE_STALE_S = 15.0
START_WINDOW_S = 30.0
MONO_RE = re.compile(r"\bevent=(\w+) mono_ns=(\d+)")


def run(cmd):
    """run: a read-only command's stdout, or None with the error printed."""
    try:
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=30,
                             check=False)
    except (OSError, subprocess.TimeoutExpired) as e:
        print(f"error: {' '.join(cmd)}: {e}")
        return None
    if res.returncode != 0:
        print(f"error: {' '.join(cmd)}: exit {res.returncode}: "
              f"{res.stderr.strip()[:300]}")
        return None
    return res.stdout


def unit_props(ctl, unit, names):
    """unit_props: selected `systemctl show` properties as a dict."""
    out = run(ctl + ["show", unit] + [f"--property={n}" for n in names])
    if out is None:
        return {}
    return dict(line.split("=", 1) for line in out.splitlines() if "=" in line)


def unit_state(ctl, unit):
    """unit_state: (is-enabled, is-active); never raises."""
    def one(verb):
        """one: one systemctl state word (non-zero exit is normal here)."""
        try:
            return subprocess.run(ctl + [verb, unit], capture_output=True,
                                  text=True, timeout=30,
                                  check=False).stdout.strip()
        except (OSError, subprocess.TimeoutExpired) as e:
            return f"error: {e}"
    return one("is-enabled"), one("is-active")


def journal_events(jctl, invocation):
    """journal_events: [(event, mono_ns, line)] of this invocation's lines."""
    out = run(jctl + [f"_SYSTEMD_INVOCATION_ID={invocation}", "-o", "cat",
                      "--no-pager"])
    if out is None:
        return None
    return [(m.group(1), int(m.group(2)), x)
            for x in out.splitlines() for m in [MONO_RE.search(x)] if m]


def heartbeat_max(events, field):
    """heartbeat_max: the largest integer `field=` value in heartbeat and
    dump_done lines (dump_done is logged right after every dump, so a dump
    that ends after the last heartbeat is still counted)."""
    best = None
    for ev, _ns, line in events or []:
        m = re.search(rf"\b{field}=(\d+)\b", line) \
            if ev in ("heartbeat", "dump_done") else None
        if m:
            best = max(best or 0, int(m.group(1)))
    return best


def proc_memory_kib(pid):
    """proc_memory_kib: {VmHWM, VmPeak, VmData, VmRSS} in KiB, or {}."""
    out = {}
    try:
        with open(f"/proc/{pid}/status", encoding="ascii") as fh:
            for line in fh:
                key, _, rest = line.partition(":")
                if key in ("VmHWM", "VmPeak", "VmData", "VmRSS"):
                    out[key] = int(rest.split()[0])
    except (OSError, ValueError, IndexError):
        return {}
    return out


def memory_controller_enabled():
    """memory_controller_enabled: is 'memory' among the root cgroup's controllers?"""
    try:
        with open("/sys/fs/cgroup/cgroup.controllers", encoding="ascii") as fh:
            return "memory" in fh.read().split()
    except OSError:
        return None


def read_snapshot(path):
    """read_snapshot: (parsed snapshot, error text)."""
    try:
        with open(path, encoding="utf-8") as fh:
            return json.load(fh), None
    except (OSError, ValueError) as e:
        return None, str(e)


def analyse(samples):
    """analyse: timing results from [(mono_ns, snapshot)] samples.

    Pure function (tested in test_exporter). Returns a dict:
      caught_up_ns: first sample time with no log catching up, or None;
      max_seq_gap_s: longest time between observed seq changes (the gap
        still open at the end counts too);
      seq_changes_while_dumping: seq changes seen with storage running;
      dump_runs: [(running_seen_s, sum of file duration_s)] per finished run;
      dump_errors: sorted distinct (file, error, exit_status) seen in ANY
        snapshot, plus ("run", storage error, None) for run-level errors.
    """
    caught_up_ns, last_seq, last_change, max_gap = None, None, None, 0.0
    changes_dumping, runs, run_start, prev_running = 0, [], None, False
    errors = set()
    for mono, snap in samples:
        logs = snap.get("logs") or {}
        # caught up only with every log present and read to its end: a
        # missing or empty log is "not catching up" without any work done
        # ...and without a read error (an unreadable log is "not catching
        # up" too, but it has not been read to its end)
        if caught_up_ns is None and logs and all(
                v.get("exists") and (v.get("size") or 0) > 0 and
                not v.get("catching_up") and not v.get("error") and
                v.get("offset") == v.get("size") for v in logs.values()):
            caught_up_ns = mono
        st = snap.get("storage") or {}
        if st.get("error"):
            errors.add(("run", str(st["error"]), None))
        for f in st.get("files") or []:
            if f.get("error") or f.get("exit_status") != 0:
                errors.add((str(f.get("file")), str(f.get("error")),
                            f.get("exit_status")))
        running = bool(st.get("running"))
        seq = snap.get("seq")
        if seq != last_seq:
            if last_change is not None:
                max_gap = max(max_gap, (mono - last_change) / 1e9)
                if running:
                    changes_dumping += 1
            last_seq, last_change = seq, mono
        if running and not prev_running:
            run_start = mono
        if prev_running and not running and run_start is not None:
            files = st.get("files") or []
            runs.append(((mono - run_start) / 1e9,
                         round(sum(f.get("duration_s") or 0 for f in files),
                               3)))
        prev_running = running
    if samples and last_change is not None:
        max_gap = max(max_gap, (samples[-1][0] - last_change) / 1e9)
    return {"caught_up_ns": caught_up_ns, "max_seq_gap_s": round(max_gap, 1),
            "seq_changes_while_dumping": changes_dumping, "dump_runs": runs,
            "dump_errors": sorted(errors, key=str)}


def main(argv=None):
    """main: measure, print one line per check, exit with the FAIL count."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--unit", required=True)
    ap.add_argument("--product-unit", required=True)
    ap.add_argument("--snapshot", default="/run/plant-monitor-view/snapshot.json")
    ap.add_argument("--duration-s", type=float, default=420.0)
    ap.add_argument("--sample-s", type=float, default=1.0)
    ap.add_argument("--user", action="store_true",
                    help="use the user manager (local test)")
    args = ap.parse_args(argv)
    ctl = ["systemctl"] + (["--user"] if args.user else [])
    if args.user:
        jctl = ["journalctl", "--user"]
    elif os.geteuid() == 0:
        jctl = ["journalctl"]
    else:
        jctl = ["sudo", "-n", "journalctl"]
    counts = {"FAIL": 0, "NOT MEASURED": 0}

    def result(ok, text):
        """result: print PASS/FAIL (ok True/False) or NOT MEASURED (None)."""
        word = {True: "PASS", False: "FAIL", None: "NOT MEASURED"}[ok]
        if word in counts:
            counts[word] += 1
        print(f"{word}: {text}", flush=True)

    def finish():
        """finish: the RESULT line; the exit status counts both kinds."""
        print(f"== RESULT: {counts['FAIL']} failed, {counts['NOT MEASURED']} "
              f"not measured")
        return counts["FAIL"] + counts["NOT MEASURED"]

    product_before = unit_state(ctl, args.product_unit)
    print(f"== product unit {args.product_unit}: enabled={product_before[0]} "
          f"active={product_before[1]}")
    props = unit_props(ctl, args.unit, ["ActiveState", "InvocationID",
                                         "ActiveEnterTimestampMonotonic",
                                         "MainPID"])
    if props.get("ActiveState") != "active" or not props.get("InvocationID"):
        result(False, f"{args.unit} is not active ({props or 'no properties'})")
        return finish()
    start_ns = int(props.get("ActiveEnterTimestampMonotonic", "0")) * 1000
    age_s = (time.clock_gettime_ns(time.CLOCK_MONOTONIC) - start_ns) / 1e9
    print(f"== {args.unit} active for {age_s:.1f} s; sampling "
          f"{args.snapshot} every {args.sample_s} s for {args.duration_s} s")

    samples, read_errors, before_first = [], 0, 0
    pid = props.get("MainPID", "0")
    mem = {}
    end = time.monotonic() + args.duration_s
    while time.monotonic() < end:
        now_mem = proc_memory_kib(pid) if pid not in ("", "0") else {}
        for k, v in now_mem.items():
            mem[k] = max(mem.get(k, 0), v)
        snap, err = read_snapshot(args.snapshot)
        if snap is None and not samples:
            before_first += 1   # the first snapshot is not written yet
        elif snap is None:
            read_errors += 1    # a snapshot existed: this read should work
            if read_errors <= 3:
                print(f"snapshot read error: {err}")
        else:
            samples.append((time.clock_gettime_ns(time.CLOCK_MONOTONIC), snap))
        time.sleep(args.sample_s)

    events = journal_events(jctl, props["InvocationID"])
    start = next((ns for ev, ns, _ in events or [] if ev == "start"), None)
    beat = next((ns for ev, ns, _ in events or [] if ev == "heartbeat"), None)
    if start is None or beat is None:
        result(False, f"start/heartbeat lines not found in the journal "
                      f"(start={start}, heartbeat={beat})")
    else:
        delay = (beat - start) / 1e9
        result(delay < HEARTBEAT_LIMIT_S,
               f"first heartbeat {delay:.3f} s after the start line "
               f"(limit {HEARTBEAT_LIMIT_S:.0f} s)")

    if not samples:
        result(False, f"no snapshot could be read in {args.duration_s:.0f} s")
        return finish()
    print(f"info: {before_first} reads before the first snapshot existed")
    a = analyse(samples)
    if age_s > START_WINDOW_S:
        result(None, f"catch-up: the unit started {age_s:.0f} s before "
                     f"sampling (start it just before this check)")
    elif a["caught_up_ns"] is None:
        result(False, f"catch-up: logs still catching up after "
                      f"{args.duration_s:.0f} s")
    else:
        bound = "at most " if a["caught_up_ns"] == samples[0][0] else ""
        result(True, f"catch-up done {bound}"
                     f"{(a['caught_up_ns'] - start_ns) / 1e9:.1f} s after the "
                     f"unit became active (sample period {args.sample_s} s)")
    result(a["max_seq_gap_s"] <= PAGE_STALE_S,
           f"longest gap between snapshot seq changes {a['max_seq_gap_s']} s "
           f"(page calls the exporter stale after {PAGE_STALE_S:.0f} s; "
           f"sample period {args.sample_s} s)")
    if not a["dump_runs"]:
        result(None, "storage-dump: no complete run observed in the window")
    else:
        for seen_s, files_s in a["dump_runs"]:
            print(f"info: storage-dump run seen running {seen_s:.1f} s; "
                  f"sum of file duration_s {files_s} s")
        result(a["seq_changes_while_dumping"] > 0,
               f"snapshots kept advancing during dumps "
               f"({a['seq_changes_while_dumping']} seq changes while running)")
    for name, err, code in a["dump_errors"]:
        print(f"error seen: storage-dump {name}: error={err} exit={code}")
    result(not a["dump_errors"],
           f"no storage-dump error in any of {len(samples)} snapshots "
           f"({len(a['dump_errors'])} distinct error(s) seen)")
    for name, log in sorted((samples[-1][1].get("logs") or {}).items()):
        print(f"info: log {name}: exists={log.get('exists')} "
              f"size={log.get('size')} offset={log.get('offset')} "
              f"error={log.get('error')}")
    st = samples[-1][1].get("storage") or {}
    files = st.get("files")
    if files is None:
        result(None, "storage-dump: no result yet in the last snapshot")
    else:
        bad = [f for f in files if f.get("exit_status") != 0 or f.get("error")]
        for f in files:
            print(f"info: dump {f.get('file')}: exit={f.get('exit_status')} "
                  f"duration_s={f.get('duration_s')} error={f.get('error')} "
                  f"records={(f.get('summary') or {}).get('records')}")
        result(bool(files) and not bad and st.get("error") is None,
               f"storage-dump result: {len(files)} file(s), {len(bad)} "
               f"with an error or non-zero exit, run error={st.get('error')}")
    if read_errors:
        result(False, f"{read_errors} snapshot reads failed")

    usage = unit_props(ctl, args.unit, ["MemoryPeak", "MemoryCurrent",
                                         "MemoryMax", "CPUUsageNSec",
                                         "NRestarts", "ActiveState",
                                         "InvocationID", "ControlGroup"])
    print("info: " + " ".join(f"{k}={v}" for k, v in sorted(usage.items())))
    enforced = memory_controller_enabled()
    print(f"info: memory cgroup controller enabled: {enforced} "
          f"(MemoryMax= is enforced only if True); MemoryPeak="
          f"{usage.get('MemoryPeak')!r}")
    child = heartbeat_max(events, "child_maxrss_kib")
    print(f"info: main process /proc peaks (KiB): {mem or 'unreadable'}; "
          f"largest finished storage-dump (heartbeat child_maxrss_kib): {child}")
    if "VmHWM" not in mem:
        result(None, f"peak memory: /proc/{pid}/status not readable")
    elif not child:
        result(None, "peak memory: no finished storage-dump recorded "
                     f"(child_maxrss_kib={child}); the dump's memory is unknown")
    else:
        total = mem["VmHWM"] + child
        result(total < MEMORY_BUDGET_KIB,
               f"peak memory {total / 1024:.1f} MiB = main VmHWM "
               f"{mem['VmHWM'] / 1024:.1f} + largest dump {child / 1024:.1f} "
               f"(upper bound: the dump figure includes the forked exporter, "
               f"so the exporter is counted twice) vs the 64 MiB budget, "
               f"{'enforced by MemoryMax' if enforced else 'NOT enforced on this kernel: measured only'}")
    same = usage.get("InvocationID") == props["InvocationID"]
    result(usage.get("NRestarts") == "0" and same and
           usage.get("ActiveState") == "active",
           f"exporter still active, same invocation, no restarts "
           f"(NRestarts={usage.get('NRestarts')}, same invocation={same})")
    product_after = unit_state(ctl, args.product_unit)
    result(product_after == product_before,
           f"product unit unchanged: enabled={product_after[0]} "
           f"active={product_after[1]}")
    return finish()


if __name__ == "__main__":
    sys.exit(main())
