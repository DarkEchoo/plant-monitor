#!/usr/bin/env python3
"""plant_monitor_view: read-only snapshot exporter for the Cockpit page.

It follows the plant-monitor text logs, runs storage-dump now and then,
and writes ONE bounded JSON snapshot for the Cockpit page to read. It never
writes, locks, signals or connects to anything of the product: it only
reads product files and writes its own snapshot. The systemd unit
(deploy/cockpit/plant-monitor-view@.service) enforces this with a
sandbox; this program is written so it never needs to try.

Not part of the product and not a graded OS mechanism (CLAUDE.md allows
Python in an interface directory). Standard library only.

Exit status: 0 after SIGTERM/SIGINT, 1 if the snapshot cannot be written,
2 for a usage error.
"""

import argparse
import collections
import copy
import errno
import glob
import json
import os
import re
import resource
import select
import signal
import subprocess
import sys
import threading
import time

SCHEMA_VERSION = 1
LINE_CAP_CHARS = 400            # characters kept of one log line
RING_LINES = 200                # recent lines kept per log
TIMELINE_MAX = 50               # fault/recovery events kept
READ_CHUNK_BYTES = 64 * 1024
TICK_READ_CAP_BYTES = 1024 * 1024   # bytes read per log per tick
# Wall time one tick may spend reading logs. Under CPUQuota= every CPU
# millisecond costs many wall milliseconds, so catch-up is bounded by time,
# not only by bytes: a snapshot is written every tick (interval + budget
# stays well under the page's 15 s staleness limit), and catch-up simply
# takes more ticks. Each log still gets at least one chunk per tick.
TICK_WORK_BUDGET_S = 2.0
PARTIAL_CAP_BYTES = 64 * 1024   # an unfinished last line kept at most
SNAPSHOT_CAP_BYTES = 512 * 1024
REPORT_CAP_BYTES = 64 * 1024
REPORTS_MAX = 5
DUMP_TAIL_RECORDS = 20
DUMP_DEADLINE_S = 30.0          # one storage file
DUMP_TOTAL_DEADLINE_S = 60.0    # every storage file in one run
DUMP_FILES_MAX = 8              # newest storage files dumped per run
DUMP_POLL_S = 1.0               # wait for output at most this long
HEARTBEAT_INTERVAL_S = 60.0

KV_RE = re.compile(r'([A-Za-z0-9_.]+)=(?:"([^"]*)"|(\S*))')
LABELS = ("LIVE", "SIMULATED", "UNKNOWN")

# Events that belong on the fault/recovery timeline, by source.
TIMELINE_EVENTS = {
    "supervisor": {"supervisor_start", "previous_run", "child_start",
                   "child_start_failed", "heartbeat_first", "child_exit",
                   "child_hung", "child_kill", "child_degraded",
                   "child_recovered", "child_state", "child_gave_up",
                   "child_not_restarted", "restart_scheduled",
                   "stop_requested", "emergency_stop", "supervisor_exit",
                   "lock_busy", "unknown_child_exit"},
    "hub": {"hub_start", "boot_id", "store_recovery", "possible_gap",
            "stopping", "exit", "lock_busy", "mixed_logs", "drain_limit",
            "conn_refused"},
    "light": {"hub_sink_open", "hub_drop", "exit", "hub_sink_error",
              "store_error"},
    "soil": {"hub_sink_open", "hub_drop", "exit", "hub_sink_error",
             "store_error"},
}


_LAST_ERRORS = {}
# note_error runs in two threads: the main loop and the DumpWorker thread.
# The lock makes the check-then-set on _LAST_ERRORS one step, so a change is
# logged exactly once. It is never held while logging (slow I/O).
_ERRORS_LOCK = threading.Lock()


def note_error(key, error):
    """note_error: log an error path when it starts, changes or clears.

    Each failing read is also in the snapshot; the journal gets one line per
    change instead of one per tick. Safe to call from any thread.
    """
    with _ERRORS_LOCK:
        if _LAST_ERRORS.get(key) == error:
            return
        _LAST_ERRORS[key] = error
    if error is None:
        log_event("UNKNOWN", "error_cleared", what=key)
    else:
        log_event("UNKNOWN", "error", what=key, error=f'"{error}"')


def parse_line(text):
    """parse_line: one log line as (label, fields).

    The label is the first word when it has no '='; fields are key=value
    pairs, with "quoted values" allowed. Unknown shapes give empty fields.
    """
    words = text.split(None, 1)
    label = None
    if words and "=" not in words[0]:
        label = words[0]
    fields = {}
    for m in KV_RE.finditer(text):
        fields[m.group(1)] = m.group(2) if m.group(2) is not None \
            else m.group(3)
    return label, fields


def to_int(value):
    """to_int: a field as an int, or None if it is absent or not a number."""
    try:
        return int(value)
    except (TypeError, ValueError):
        return None


def label_class(label):
    """label_class: LIVE, SIMULATED, UNKNOWN or unlabeled."""
    return label if label in LABELS else "unlabeled"


class LogFollower:
    """LogFollower: follows one append-only log by byte offset.

    Each tick it opens the file read-only (O_NOATIME when allowed), reads at
    most TICK_READ_CAP_BYTES of new data, and closes it again, so it holds
    no product file between ticks. A new inode or a shorter file means the
    log was replaced or truncated: it is read again from the start and the
    derived state is reset.
    """

    def __init__(self, source, path, timeline):
        """__init__: a follower for one named source and path."""
        self.source = source
        self.path = path
        self.timeline = timeline
        self.inode = None
        self.offset = 0
        self.size = None
        self.partial = b""
        self.exists = False
        self.error = None
        self.truncations = 0
        self.catching_up = False
        self.lines = collections.deque(maxlen=RING_LINES)
        self.reset_state()

    def reset_state(self):
        """reset_state: forget everything derived from the file's lines."""
        self.labels = {"LIVE": 0, "SIMULATED": 0, "UNKNOWN": 0,
                       "unlabeled": 0}
        self.line_count = 0
        self.last_mono_ns = None
        self.derived = {}
        self.lines.clear()
        kept = [e for e in self.timeline if e["source"] != self.source]
        self.timeline.clear()
        self.timeline.extend(kept)

    def poll(self, deadline=None):
        """poll: read what was appended since the last tick.

        Reads at most TICK_READ_CAP_BYTES, and stops after the first chunk
        once time.monotonic() reaches `deadline` (None: no time bound).
        """
        flags = os.O_RDONLY | os.O_CLOEXEC
        noatime = getattr(os, "O_NOATIME", 0)
        try:
            try:
                fd = os.open(self.path, flags | noatime)
            except PermissionError:
                fd = os.open(self.path, flags)   # O_NOATIME needs ownership
        except FileNotFoundError:
            if self.exists:
                self.truncations += 1
            self.exists, self.error, self.inode, self.size = \
                False, "missing", None, None
            self.offset, self.partial = 0, b""
            self.catching_up = False     # nothing to catch up; never block dumps
            self.reset_state()
            return
        except OSError as e:
            self.error = f"open: {e.strerror} (errno {e.errno})"
            self.catching_up = False     # unreadable: reported, never blocks dumps
            return
        try:
            st = os.fstat(fd)
            if self.inode is not None and (st.st_ino != self.inode or
                                           st.st_size < self.offset):
                self.truncations += 1
                self.offset, self.partial = 0, b""
                self.reset_state()
            self.inode, self.size = st.st_ino, st.st_size
            self.exists, self.error = True, None
            budget = TICK_READ_CAP_BYTES
            while budget > 0 and self.offset < st.st_size:
                want = min(READ_CHUNK_BYTES, budget, st.st_size - self.offset)
                chunk = os.pread(fd, want, self.offset)
                if not chunk:
                    break
                self.offset += len(chunk)
                budget -= len(chunk)
                self.feed(chunk)
                if deadline is not None and time.monotonic() >= deadline:
                    break
            self.catching_up = self.offset < st.st_size
        except OSError as e:
            self.error = f"read: {e.strerror} (errno {e.errno})"
            self.catching_up = False     # unreadable: reported, never blocks dumps
        finally:
            try:
                os.close(fd)
            except OSError as e:
                self.error = f"close: {e.strerror} (errno {e.errno})"

    def feed(self, chunk):
        """feed: split bytes into whole lines; keep an unfinished last line."""
        data = self.partial + chunk
        *whole, rest = data.split(b"\n")
        self.partial = rest[-PARTIAL_CAP_BYTES:]
        for raw in whole:
            self.take(raw.decode("utf-8", "replace")[:LINE_CAP_CHARS * 4])

    def take(self, text):
        """take: count one line, keep it in the ring and update the state."""
        label, fields = parse_line(text)
        self.labels[label_class(label)] += 1
        self.line_count += 1
        mono = to_int(fields.get("mono_ns"))
        if mono is not None:
            self.last_mono_ns = mono
        self.lines.append(text[:LINE_CAP_CHARS])
        event = fields.get("event")
        if event is None:
            return
        handler = {"supervisor": take_supervisor, "hub": take_hub}.get(
            self.source, take_capture)
        handler(self.derived, event, label, fields)
        if event in TIMELINE_EVENTS.get(self.source, ()):
            self.timeline.append({
                "source": self.source, "event": event,
                "label": label_class(label), "mono_ns": mono,
                "fields": {k: v for k, v in fields.items()
                           if k not in ("event", "mono_ns")}})

    def summary(self):
        """summary: this log's metadata, state and recent lines."""
        return {"path": self.path, "exists": self.exists,
                "error": self.error, "inode": self.inode, "size": self.size,
                "offset": self.offset, "catching_up": self.catching_up,
                "truncations": self.truncations, "lines": self.line_count,
                "labels": dict(self.labels),
                "last_mono_ns": self.last_mono_ns,
                "state": self.derived, "recent": list(self.lines)}


def take_supervisor(d, event, label, f):
    """take_supervisor: track the supervisor and each child from its log."""
    children = d.setdefault("children", {})
    sup = d.setdefault("supervisor", {})
    mono = to_int(f.get("mono_ns"))
    if event == "supervisor_start":
        d["children"] = children = {}
        sup.clear()
        sup.update({"state": "running", "pid": to_int(f.get("pid")),
                    "start_mono_ns": mono, "boot_id": f.get("boot_id")})
    elif event == "supervisor_exit":
        sup.update({"state": "exited", "exit_status": to_int(f.get("status")),
                    "exit_mono_ns": mono})
    elif event == "stop_requested":
        sup["stop_requested_mono_ns"] = mono
    elif event == "previous_run":
        sup["previous_run"] = f.get("state")
    elif event == "heartbeat":
        d["status_line"] = {k: f.get(k) for k in (
            "running", "waiting", "gave_up", "restarts", "degraded",
            "hangs", "hb_malformed")}
        d["status_mono_ns"] = mono
    name = f.get("name")
    if name is None or not event.startswith(("child_", "heartbeat_first",
                                             "restart_")):
        return
    c = children.setdefault(name, {"starts": 0, "exits": 0, "hangs": 0,
                                   "degraded": 0, "recovered": 0,
                                   "state": "unknown"})
    c["last_event"], c["last_event_mono_ns"] = event, mono
    if event == "child_start":
        c.update({"starts": c["starts"] + 1, "pid": to_int(f.get("pid")),
                  "attempt": to_int(f.get("attempt")), "state": "starting",
                  "start_mono_ns": mono, "hb_first_after_ns": None})
    elif event == "heartbeat_first":
        c.update({"state": f.get("state", "OK").lower() == "ok"
                  and "running" or "degraded",
                  "hb_first_after_ns": to_int(f.get("after_ns"))})
    elif event == "child_state":
        c["state"] = "degraded" if f.get("state") == "DEGRADED" \
            else "running"
    elif event == "child_exit":
        c.update({"exits": c["exits"] + 1, "state": "exited",
                  "exit": {k: f.get(k) for k in ("signal", "exit_status",
                                                 "end", "stop_requested")}})
    elif event == "child_hung":
        c.update({"hangs": c["hangs"] + 1, "state": "hung"})
    elif event == "child_degraded":
        c.update({"degraded": c["degraded"] + 1, "state": "degraded"})
    elif event == "child_recovered":
        c.update({"recovered": c["recovered"] + 1, "state": "running"})
    elif event == "child_gave_up":
        c["state"] = "gave_up"


def take_hub(d, event, label, f):
    """take_hub: track the hub's run, storage syncs and accepted readings."""
    mono = to_int(f.get("mono_ns"))
    if event == "hub_start":
        for k in ("accepted", "accepted_counts", "store_sync", "exit",
                  "stopping", "advice", "heartbeat"):
            d.pop(k, None)
        d["run_start_mono_ns"] = mono
        d["pid"] = to_int(f.get("pid"))
    elif event == "boot_id":
        d["boot_id"] = f.get("boot_id")
    elif event == "accepted":
        sensor = f.get("sensor", "unknown")
        d.setdefault("accepted", {})[sensor] = {
            "label": label_class(label), "mono_ns": mono,
            "sequence": to_int(f.get("sequence")),
            "source_sequence": to_int(f.get("source_sequence")),
            "valid": f.get("valid") == "1"}
        counts = d.setdefault("accepted_counts", {})
        counts[sensor] = counts.get(sensor, 0) + 1
    elif event == "store_sync":
        d["store_sync"] = {"mono_ns": mono,
                           "first_sequence": to_int(f.get("first_sequence")),
                           "last_sequence": to_int(f.get("last_sequence")),
                           "reason": f.get("reason")}
    elif event in ("advice", "heartbeat", "stopping", "exit",
                   "store_recovery"):
        d[event] = dict(f, label=label_class(label))


def take_capture(d, event, label, f):
    """take_capture: track one capture's run, its latest attempt
    ("sample"), and apart from it the latest valid reading and the latest
    failed attempt of this run, each with its raw values and unit."""
    mono = to_int(f.get("mono_ns"))
    if event == "hub_sink_open":
        for k in ("sample", "last_valid", "last_failed", "exit",
                  "hub_counts"):
            d.pop(k, None)
        d.update({"run_start_mono_ns": mono, "pid": to_int(f.get("pid")),
                  "boot_id": f.get("boot_id"), "samples": 0,
                  "invalid": 0, "hub_drops": 0})
    elif event == "sample":
        d["samples"] = d.get("samples", 0) + 1
        if f.get("valid") != "1":
            d["invalid"] = d.get("invalid", 0) + 1
        d["sample"] = {
            "label": label_class(label), "mono_ns": mono,
            "wall_ns": to_int(f.get("wall_ns")),
            "clock_trust": f.get("clock_trust"),
            "seq": to_int(f.get("seq")), "valid": f.get("valid") == "1",
            "value": to_int(f.get("value")), "unit": f.get("unit"),
            "i2c": f.get("i2c"), "errno": to_int(f.get("errno")),
            "stage": f.get("stage"),
            "rejected_value": f.get("rejected_value"),
            "raw_count": to_int(f.get("raw_count"))}
        d["last_valid" if d["sample"]["valid"] else "last_failed"] = \
            d["sample"]
    elif event == "hub_drop":
        d["hub_drops"] = d.get("hub_drops", 0) + 1
    elif event in ("exit", "hub_counts"):
        d[event] = dict(f, label=label_class(label))


# storage-dump processes given up on (deadline or stop). They cannot be
# killed (the sandbox forbids signals); while one is alive no new dump
# starts, so at most one is ever left over. poll() reaps it when it ends.
_ABANDONED = []


def run_storage_dump(dump_bin, data_dir, should_stop=lambda: False):
    """run_storage_dump: summary and last records of each storage file.

    storage-dump is the project's own read-only decoder; this never decodes
    binary records itself. Output is read with select() and a deadline, so
    a dump that hangs without output cannot block the exporter, and a stop
    request is noticed within DUMP_POLL_S. There is no kill (the sandbox
    forbids it): a run past its deadline is abandoned (pipes closed, so its
    next write fails) and reported as timed out.
    """
    _ABANDONED[:] = [p for p in _ABANDONED if p.poll() is None]  # reap
    if _ABANDONED:
        err = ("previous storage-dump still running (pid "
               + ",".join(str(p.pid) for p in _ABANDONED) + "); not started")
        note_error("storage_dump", err)
        return {"files": [], "error": err, "skipped_files": 0,
                "ran_mono_ns": time.clock_gettime_ns(time.CLOCK_MONOTONIC)}
    try:
        files = sorted(os.path.join(data_dir, n) for n in os.listdir(data_dir)
                       if n.startswith("plant-") and n.endswith(".log"))
        note_error("storage_list", None)
    except OSError as e:
        err = f"list {data_dir}: {e.strerror} (errno {e.errno})"
        note_error("storage_list", err)
        return {"files": [], "error": err, "skipped_files": 0,
                "ran_mono_ns": time.clock_gettime_ns(time.CLOCK_MONOTONIC)}
    skipped = max(0, len(files) - DUMP_FILES_MAX)
    files = files[-DUMP_FILES_MAX:]
    run_started = time.monotonic()
    results = []
    for path in files:
        results.append(dump_one(dump_bin, path, run_started, should_stop))
    return {"files": results, "error": None, "skipped_files": skipped,
            "ran_mono_ns": time.clock_gettime_ns(time.CLOCK_MONOTONIC)}


def dump_one(dump_bin, path, run_started, should_stop):
    """dump_one: run storage-dump on one file within both deadlines."""
    started = time.monotonic()
    deadline = min(started + DUMP_DEADLINE_S,
                   run_started + DUMP_TOTAL_DEADLINE_S)
    entry = {"file": path, "exit_status": None, "summary": None,
             "records_tail": [], "bad_lines": 0, "error": None,
             "stderr": None, "duration_s": None}
    if time.monotonic() >= deadline or should_stop():
        entry["error"] = "not run (time budget used or stopping)"
        return entry
    try:
        proc = subprocess.Popen([dump_bin, path], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, close_fds=True)
    except OSError as e:
        entry["error"] = f"spawn: {e.strerror} (errno {e.errno})"
        note_error("storage_dump_spawn", entry["error"])
        return entry
    note_error("storage_dump_spawn", None)
    tail = collections.deque(maxlen=DUMP_TAIL_RECORDS)
    bufs = {proc.stdout.fileno(): b"", proc.stderr.fileno(): b""}
    open_fds = set(bufs)
    err_text = b""
    while open_fds:
        remaining = deadline - time.monotonic()
        if remaining <= 0 or should_stop():
            entry["error"] = "timeout" if remaining <= 0 else "stopped"
            break
        try:
            ready, _, _ = select.select(list(open_fds), [], [],
                                        min(remaining, DUMP_POLL_S))
        except InterruptedError:
            continue
        for fd in ready:
            try:
                chunk = os.read(fd, READ_CHUNK_BYTES)
            except OSError as e:
                entry["error"] = f"read: {e.strerror} (errno {e.errno})"
                chunk = b""
            if not chunk:
                open_fds.discard(fd)
                continue
            if fd == proc.stderr.fileno():
                err_text = (err_text + chunk)[:4096]
                continue
            data = bufs[fd] + chunk
            *lines, rest = data.split(b"\n")
            bufs[fd] = rest[-PARTIAL_CAP_BYTES:]
            for raw in lines:
                take_dump_line(entry, tail,
                               raw.decode("utf-8", "replace")[:LINE_CAP_CHARS])
    proc.stdout.close()
    proc.stderr.close()
    if entry["error"] is not None and proc.poll() is None:
        _ABANDONED.append(proc)
    if entry["error"] is None:
        try:
            entry["exit_status"] = proc.wait(
                timeout=max(0.1, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            entry["error"] = "timeout"
            _ABANDONED.append(proc)
    if entry["error"]:
        note_error("storage_dump", f"{os.path.basename(path)}: {entry['error']}")
    else:
        note_error("storage_dump", None)
    entry["stderr"] = err_text.decode("utf-8", "replace").strip()[
        :LINE_CAP_CHARS] or None
    entry["records_tail"] = list(tail)
    entry["duration_s"] = round(time.monotonic() - started, 3)
    return entry


def poll_followers(followers, deadline, first):
    """poll_followers: one tick's log reading, bounded by `deadline`.

    The starting log rotates (`first`), so a log late in the list is not
    always the one left with the least time.
    """
    n = len(followers)
    for i in range(n):
        followers[(first + i) % n].poll(deadline)


def usage_fields():
    """usage_fields: this process's CPU time and peak memory, for heartbeats.

    getrusage works without the kernel's memory cgroup controller (the
    project Pi boots with cgroup_disable=memory, so MemoryMax= is not
    enforced there and MemoryPeak is not available). ru_maxrss is in KiB on
    Linux; for children it is the largest single finished storage-dump.
    """
    me = resource.getrusage(resource.RUSAGE_SELF)
    kids = resource.getrusage(resource.RUSAGE_CHILDREN)
    return {"cpu_ms": int((me.ru_utime + me.ru_stime) * 1000),
            "maxrss_kib": me.ru_maxrss,
            "child_cpu_ms": int((kids.ru_utime + kids.ru_stime) * 1000),
            "child_maxrss_kib": kids.ru_maxrss}


class DumpWorker:
    """DumpWorker: runs storage-dump in a background thread.

    A slow dump (up to DUMP_TOTAL_DEADLINE_S) must never delay a snapshot:
    the main loop keeps writing snapshots with the last completed result
    and a `running` flag.
    """

    def __init__(self, dump_bin, data_dir, should_stop):
        """__init__: nothing runs until start()."""
        self.dump_bin, self.data_dir = dump_bin, data_dir
        self.should_stop = should_stop
        self.lock = threading.Lock()
        self.thread = None
        self.result = None
        self.started_mono_ns = None
        self.deferred = False        # due, but waiting for log catch-up

    def running(self):
        """running: is a dump in progress?"""
        return self.thread is not None and self.thread.is_alive()

    def start(self):
        """start: begin one dump unless one is already running."""
        if self.running():
            return False
        self.started_mono_ns = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
        self.thread = threading.Thread(target=self.run, name="storage-dump",
                                       daemon=True)
        self.thread.start()
        return True

    def run(self):
        """run: the thread body; any failure becomes an error result."""
        try:
            res = run_storage_dump(self.dump_bin, self.data_dir,
                                   self.should_stop)
        except Exception as e:      # never let the thread die silently
            res = {"files": [], "error": f"exporter error: {e!r}",
                   "skipped_files": 0, "ran_mono_ns":
                   time.clock_gettime_ns(time.CLOCK_MONOTONIC)}
            note_error("storage_dump", res["error"])
        with self.lock:
            self.result = res
        files = res.get("files") or []
        log_event("UNKNOWN", "dump_done", files=len(files),
                  failed=sum(1 for f in files
                             if f.get("error") or f.get("exit_status") != 0),
                  **usage_fields())

    def view(self):
        """view: a private copy of the last result plus the running state.

        Deep copy: a snapshot that is too big is trimmed in place
        (trim_everything empties each file's records_tail), and that must
        not change the stored result that later snapshots are built from.
        """
        with self.lock:
            res = copy.deepcopy(self.result) if self.result \
                else {"files": None}
        res["running"] = self.running()
        res["deferred_for_catch_up"] = self.deferred
        res["started_mono_ns"] = self.started_mono_ns
        return res

    def join(self, timeout_s):
        """join: wait for the thread (it checks should_stop every second)."""
        if self.thread is not None:
            self.thread.join(timeout_s)


def take_dump_line(entry, tail, line):
    """take_dump_line: sort one storage-dump line into summary/BAD/tail."""
    if " summary " in line:
        label, fields = parse_line(line)
        entry["summary"] = fields | {"label": label}
    elif line.startswith("BAD "):
        entry["bad_lines"] += 1
    else:
        tail.append(line)


def read_small(path, cap):
    """read_small: up to cap bytes of a small file, or (None, error)."""
    try:
        with open(path, "rb") as fh:
            data = fh.read(cap + 1)
    except OSError as e:
        return None, f"{e.strerror} (errno {e.errno})"
    if len(data) > cap:
        return data[:cap].decode("utf-8", "replace"), "truncated"
    return data.decode("utf-8", "replace"), None


def mtime_or_none(path):
    """mtime_or_none: a file's mtime, or None (non-ENOENT errors logged)."""
    try:
        note_error(f"stat:{os.path.basename(path)}", None)
        return int(os.stat(path).st_mtime)
    except OSError as e:
        if e.errno != errno.ENOENT:     # vanished meanwhile: not an error
            note_error(f"stat:{os.path.basename(path)}",
                       f"{e.strerror} (errno {e.errno})")
        return None


def soak_results(home):
    """soak_results: soak folders and the newest few report files."""
    try:
        with os.scandir(home) as it:
            entries = [(e.name, e.is_dir(follow_symlinks=False))
                       for e in it if e.name.startswith("soak-")]
        note_error("soak_list", None)
    except OSError as e:
        err = f"list {home}: {e.strerror} (errno {e.errno})"
        note_error("soak_list", err)
        return {"folders": [], "reports": [], "error": err}
    dirs = sorted(name for name, is_dir in entries if is_dir)
    paths = [os.path.join(home, name) for name, is_dir in entries
             if not is_dir and name.endswith("-report.txt")]
    paths.sort(key=lambda p: mtime_or_none(p) or 0, reverse=True)
    reports = []
    for path in paths[:REPORTS_MAX]:
        text, err = read_small(path, REPORT_CAP_BYTES)
        key = f"report:{os.path.basename(path)}"
        note_error(key, err if err and err != "truncated" else None)
        stderr_path = path[:-len(".txt")] + ".stderr"
        try:
            stderr_size = os.stat(stderr_path).st_size
            note_error(key + ".stderr", None)
        except OSError as e:
            stderr_size = None          # None = no stderr file, or error
            if e.errno != errno.ENOENT:
                note_error(key + ".stderr", f"{e.strerror} (errno {e.errno})")
        lines = text.splitlines() if text else []
        summary = next((parse_line(x)[1] for x in reversed(lines)
                        if "report=summary" in x), None)
        reports.append({"file": os.path.basename(path), "error": err,
                        "lines": lines, "summary": summary,
                        "stderr_bytes": stderr_size,
                        "mtime": mtime_or_none(path)})
    return {"folders": dirs, "reports": reports, "error": None}


def system_status(paths):
    """system_status: clocks, boot ID, load, memory and free disk space."""
    out = {"mono_ns": time.clock_gettime_ns(time.CLOCK_MONOTONIC),
           "realtime_ns": time.time_ns(), "errors": []}
    text, err = read_small("/proc/sys/kernel/random/boot_id", 64)
    out["boot_id"] = text.strip() if text else None
    if err:
        out["errors"].append(f"boot_id: {err}")
    note_error("boot_id", err)
    text, err = read_small("/proc/uptime", 128)
    out["uptime_s"] = first_floats(text, 1, out["errors"], "uptime", err)
    out["uptime_s"] = out["uptime_s"][0] if out["uptime_s"] else None
    text, err = read_small("/proc/loadavg", 128)
    out["loadavg"] = first_floats(text, 3, out["errors"], "loadavg", err)
    text, err = read_small("/proc/meminfo", 8192)
    note_error("meminfo", err)
    if err:
        out["errors"].append(f"meminfo: {err}")
    mem = {}
    for line in (text or "").splitlines():
        key, _, rest = line.partition(":")
        if key in ("MemTotal", "MemAvailable", "SwapTotal", "SwapFree"):
            mem[key + "_kb"] = to_int(rest.split()[0]) if rest else None
    out["memory"] = mem
    out["cpu_count"] = os.cpu_count()
    disks = {}
    for name, path in paths.items():
        try:
            st = os.statvfs(path)
            disks[name] = {"path": path,
                           "total_bytes": st.f_blocks * st.f_frsize,
                           "free_bytes": st.f_bavail * st.f_frsize}
        except OSError as e:
            disks[name] = {"path": path,
                           "error": f"{e.strerror} (errno {e.errno})"}
        note_error(f"statvfs:{name}", disks[name].get("error"))
    out["disks"] = disks
    return out


def first_floats(text, n, errors, what, err):
    """first_floats: the first n numbers of a /proc file, or None."""
    if not err and text:
        try:
            values = [float(x) for x in text.split()[:n]]
            if len(values) == n:
                note_error(what, None)
                return values
            err = "too few fields"
        except ValueError:
            err = "not a number"
    err = err or "empty"
    errors.append(f"{what}: {err}")
    note_error(what, err)
    return None


def overall_label(followers):
    """overall_label: MIXED, SIMULATED, LIVE or UNKNOWN over every log."""
    live = sum(f.labels["LIVE"] for f in followers)
    sim = sum(f.labels["SIMULATED"] for f in followers)
    if live and sim:
        return "MIXED"
    if sim:
        return "SIMULATED"
    if live:
        return "LIVE"
    return "UNKNOWN"


def build_snapshot(args, followers, timeline, storage, soak, seq):
    """build_snapshot: the JSON document, trimmed to SNAPSHOT_CAP_BYTES."""
    snap = {"schema": SCHEMA_VERSION, "seq": seq,
            "service_unit": args.service_unit,
            "label": overall_label(followers),
            "system": system_status({"data": args.data_dir,
                                     "home": args.home}),
            "logs": {f.source: f.summary() for f in followers},
            "timeline": sorted((e for e in timeline),
                               key=lambda e: e["mono_ns"] or 0),
            "storage": storage, "soak": soak,
            "intervals_ns": {"light": args.light_interval_s * 10**9,
                             "soil": args.soil_interval_s * 10**9},
            "limits": {"ring_lines": RING_LINES,
                       "timeline_max": TIMELINE_MAX,
                       "snapshot_cap_bytes": SNAPSHOT_CAP_BYTES},
            "trimmed": False}
    text = json.dumps(snap, separators=(",", ":"))
    for step in TRIM_STEPS:
        if len(text.encode()) <= SNAPSHOT_CAP_BYTES:
            break
        step(snap)
        snap["trimmed"] = True
        text = json.dumps(snap, separators=(",", ":"))
    return text


def trim_logs(keep):
    """trim_logs: a step that keeps only the newest `keep` lines per log."""
    def step(snap):
        """step: apply the cut to every log."""
        for log in snap["logs"].values():
            log["recent"] = log["recent"][-keep:] if keep else []
    return step


def trim_reports(snap):
    """trim_reports: keep the report summaries, drop the report text."""
    for r in snap["soak"]["reports"]:
        r["lines"] = r["lines"][-20:]


def trim_everything(snap):
    """trim_everything: last resort; only counts and states remain.

    What is left is bounded by constants (4 logs, TIMELINE_MAX events of
    capped lines, DUMP_FILES_MAX and REPORTS_MAX summaries).
    """
    for r in snap["soak"]["reports"]:
        r["lines"] = []
    for f in (snap["storage"] or {}).get("files") or []:
        f["records_tail"] = []
    snap["timeline"] = snap["timeline"][-10:]


TRIM_STEPS = [trim_logs(100), trim_logs(50), trim_logs(20), trim_reports,
              trim_logs(0), trim_everything]


def write_snapshot(path, text):
    """write_snapshot: replace the snapshot atomically (temp file, rename).

    This is the exporter's only write. The file is created 0640 so the
    page's group can read it.
    """
    tmp = path + ".tmp"
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_CLOEXEC  # OUTPUT-ONLY
    fd = os.open(tmp, flags, 0o640)  # OUTPUT-ONLY
    data = memoryview(text.encode())
    try:
        while data:
            data = data[os.write(fd, data):]  # OUTPUT-ONLY
    finally:
        os.close(fd)
    os.replace(tmp, path)  # OUTPUT-ONLY


_LOG_LOCK = threading.Lock()


def log_event(label, event, **fields):
    """log_event: one labelled line on stdout (the journal).

    Called from the main loop and the DumpWorker thread: the whole line,
    newline included, goes out in one write under a lock, so two lines can
    never merge in the journal (print() writes text and newline separately).
    """
    extra = "".join(f" {k}={v}" for k, v in fields.items())
    line = (f"{label} proc=view event={event} mono_ns="
            f"{time.clock_gettime_ns(time.CLOCK_MONOTONIC)}{extra}\n")
    with _LOG_LOCK:
        sys.stdout.write(line)
        sys.stdout.flush()


def parse_args(argv):
    """parse_args: command-line options (exit 2 on a usage error)."""
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--run-dir", required=True)
    p.add_argument("--data-dir", required=True)
    p.add_argument("--home", required=True)
    p.add_argument("--out", required=True, help="snapshot JSON path")
    p.add_argument("--storage-dump", required=True)
    p.add_argument("--service-unit", default=None)
    p.add_argument("--interval-s", type=float, default=5.0)
    p.add_argument("--storage-interval-s", type=float, default=300.0)
    p.add_argument("--light-interval-s", type=int, default=10)
    p.add_argument("--soil-interval-s", type=int, default=60)
    p.add_argument("--once", action="store_true",
                   help="write one snapshot and exit (tests)")
    args = p.parse_args(argv)
    if args.interval_s < 1.0 or args.storage_interval_s < 60.0:
        p.error("--interval-s must be >= 1 and --storage-interval-s >= 60")
    return args


def main(argv=None):
    """main: the polling loop; see the module docstring for exit codes."""
    args = parse_args(sys.argv[1:] if argv is None else argv)
    stop = {"signal": None}

    def on_signal(signum, _frame):
        """on_signal: remember a stop request; the loop ends cleanly."""
        stop["signal"] = signum

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGHUP, signal.SIG_IGN)

    timeline = collections.deque(maxlen=TIMELINE_MAX)
    followers = [LogFollower(name, os.path.join(args.run_dir, name + ".log"),
                             timeline)
                 for name in ("supervisor", "hub", "light", "soil")]
    worker = DumpWorker(args.storage_dump, args.data_dir,
                        lambda: stop["signal"] is not None)
    next_dump, seq = 0.0, 0
    next_heartbeat = 0.0
    log_event("UNKNOWN", "start", interval_s=args.interval_s,
              out=args.out, pid=os.getpid())
    next_tick = time.monotonic()
    if not args.once:   # first snapshot quickly; storage-dump next tick
        next_dump = time.monotonic() + args.interval_s
    while stop["signal"] is None:
        now = time.monotonic()
        if now >= next_heartbeat:   # before the tick's work: liveness
            log_event(overall_label(followers), "heartbeat", seq=seq,
                      catching_up=int(any(f.catching_up for f in followers)),
                      **usage_fields())
            next_heartbeat = now + HEARTBEAT_INTERVAL_S
        poll_followers(followers, now + TICK_WORK_BUDGET_S, seq)
        for f in followers:
            note_error(f"log:{f.source}", f.error)
        now = time.monotonic()
        catching_up = any(f.catching_up for f in followers)
        # No dump while the logs catch up: both would share the unit's CPU
        # quota, and the dump can run into its deadline (reproduced under a
        # lower CPU quota on the desktop; the Pi run reported a dump timeout).
        worker.deferred = now >= next_dump and catching_up and not args.once
        if now >= next_dump and (args.once or not catching_up) and \
                worker.start():           # never blocks the tick
            next_dump = now + args.storage_interval_s
        if args.once:
            worker.join(None)       # tests: one complete snapshot
        seq += 1
        text = build_snapshot(args, followers, timeline, worker.view(),
                              soak_results(args.home), seq)
        label = overall_label(followers)
        try:
            write_snapshot(args.out, text)
        except OSError as e:
            log_event(label, "snapshot_write_failed", errno=e.errno,
                      error=f'"{e.strerror}"')
            return 1
        if args.once:
            break
        next_tick += args.interval_s
        delay = next_tick - time.monotonic()
        if delay < 0:                    # late: skip, never stack ticks
            next_tick = time.monotonic()
            delay = 0
        time.sleep(delay)
    worker.join(3 * DUMP_POLL_S)
    log_event(overall_label(followers), "exit", status=0,
              signal=stop["signal"] or "none")
    return 0


if __name__ == "__main__":
    sys.exit(main())
