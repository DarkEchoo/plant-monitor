"""test_exporter: unit and end-to-end tests for plant_monitor_view.

Run: python3 -I -m unittest discover -s tests/interface -p 'test_*.py'
(or `make interface-test`). LIVE lines come from the soak evidence
fixture; every synthetic line is labelled SIMULATED.
"""
import collections
import contextlib
import hashlib
import io
import importlib.util
import json
import os
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SPEC = importlib.util.spec_from_file_location(
    "plant_monitor_view",
    os.path.join(ROOT, "interface", "exporter", "plant_monitor_view.py"))
pmv = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pmv)

FIXTURE = os.path.join(HERE, "fixtures", "live-soak-lines.txt")


def live_lines():
    """live_lines: the real LIVE lines of the fixture, without comments."""
    with open(FIXTURE, encoding="utf-8") as fh:
        return [x for x in fh.read().splitlines() if x and x[0] != "#"]


def write(path, text, mode="w"):
    """write: create or append a test file."""
    with open(path, mode, encoding="utf-8") as fh:
        fh.write(text)


def tree_state(root):
    """tree_state: every file's content hash, mode, mtime and atime."""
    out = {}
    for d, _dirs, files in os.walk(root):
        for name in files:
            p = os.path.join(d, name)
            fd = os.open(p, os.O_RDONLY | os.O_NOATIME)  # never bump atime
            try:
                digest = hashlib.sha256(os.read(fd, 1 << 20)).hexdigest()
            finally:
                os.close(fd)
            st = os.stat(p)
            out[p] = (digest, stat.S_IMODE(st.st_mode), st.st_mtime_ns,
                      st.st_atime_ns)
    return out


class ReadingSplitTest(unittest.TestCase):
    """ReadingSplitTest: latest valid and latest failed samples are kept
    apart, with their raw values and units, and reset with each run."""

    VALID = ("LIVE sensor=soil event=sample seq=7 valid=1 value=925 "
             "unit=raw_counts raw_count=925 stage=NONE i2c=OK errno=0 "
             "rejected_value=none wall_ns=20 mono_ns=10 clock_trust=TRUSTED")
    FAILED = ("LIVE sensor=soil event=sample seq=8 valid=0 value=none "
              "unit=raw_counts raw_count=none stage=READ i2c=IO errno=121 "
              "rejected_value=none wall_ns=40 mono_ns=30 clock_trust=TRUSTED")

    def feed(self, d, line):
        """feed: one capture line into a capture state dict."""
        label, f = pmv.parse_line(line)
        pmv.take_capture(d, f.get("event"), label, f)

    def test_failed_attempt_keeps_the_last_valid_reading(self):
        """test_failed_attempt_keeps_the_last_valid_reading: both shown."""
        d = {}
        self.feed(d, self.VALID)
        self.feed(d, self.FAILED)
        self.assertEqual(d["last_valid"]["value"], 925)
        self.assertEqual(d["last_valid"]["raw_count"], 925)
        self.assertEqual(d["last_valid"]["unit"], "raw_counts")
        self.assertEqual(d["last_valid"]["seq"], 7)
        self.assertFalse(d["last_failed"]["valid"])
        self.assertIsNone(d["last_failed"]["value"])
        self.assertEqual(d["last_failed"]["errno"], 121)
        self.assertEqual(d["last_failed"]["stage"], "READ")
        self.assertEqual(d["sample"]["seq"], 8)      # newest attempt, as before

    def test_light_keeps_millilux_and_raw_count(self):
        """test_light_keeps_millilux_and_raw_count: measured values kept."""
        d = {}
        line = next(x for x in live_lines() if "event=sample seq=1 " in x)
        self.feed(d, line)
        self.assertEqual(d["last_valid"]["value"], 628333)
        self.assertEqual(d["last_valid"]["unit"], "millilux")
        self.assertEqual(d["last_valid"]["raw_count"], 754)
        self.assertNotIn("last_failed", d)

    def test_a_new_run_forgets_the_previous_runs_readings(self):
        """test_a_new_run_forgets_the_previous_runs_readings: per run."""
        d = {}
        self.feed(d, self.VALID)
        self.feed(d, self.FAILED)
        self.feed(d, "LIVE sensor=soil event=hub_sink_open pid=5 "
                     "boot_id=b mono_ns=50")
        self.assertNotIn("last_valid", d)
        self.assertNotIn("last_failed", d)


class ParseLineTest(unittest.TestCase):
    """ParseLineTest: labels and key=value fields."""

    def test_label_and_fields(self):
        """test_label_and_fields: a real capture sample line."""
        line = next(x for x in live_lines() if "event=sample seq=1 " in x)
        label, f = pmv.parse_line(line)
        self.assertEqual(label, "LIVE")
        self.assertEqual(f["event"], "sample")
        self.assertEqual(f["value"], "628333")
        self.assertEqual(f["unit"], "millilux")

    def test_quoted_value_and_unlabelled(self):
        """test_quoted_value_and_unlabelled: quotes keep spaces."""
        label, f = pmv.parse_line('event=x note="assuming it started" n=1')
        self.assertIsNone(label)
        self.assertEqual(f["note"], "assuming it started")
        self.assertEqual(pmv.label_class(label), "unlabeled")


class FollowerTest(unittest.TestCase):
    """FollowerTest: incremental reading, replacement and bounds."""

    def setUp(self):
        """setUp: a fresh folder for each test."""
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.timeline = pmv.collections.deque(maxlen=pmv.TIMELINE_MAX)

    def tearDown(self):
        """tearDown: remove the folder."""
        self.tmp.cleanup()

    def follower(self, source):
        """follower: a LogFollower for <dir>/<source>.log."""
        return pmv.LogFollower(source, os.path.join(self.dir, source + ".log"),
                               self.timeline)

    def test_real_supervisor_fault(self):
        """test_real_supervisor_fault: the soak's light kill and restart."""
        sup = [x for x in live_lines() if "process=supervisor" in x]
        write(os.path.join(self.dir, "supervisor.log"), "\n".join(sup) + "\n")
        f = self.follower("supervisor")
        f.poll()
        child = f.derived["children"]["light"]
        self.assertEqual(child["pid"], 8519)
        self.assertEqual(child["state"], "running")
        self.assertEqual(child["exits"], 1)
        self.assertEqual(child["exit"]["signal"], "9")
        self.assertEqual(child["hb_first_after_ns"], 4716518)
        self.assertEqual(f.derived["status_line"]["restarts"], "1")
        self.assertEqual(f.labels["LIVE"], len(sup))
        events = [e["event"] for e in self.timeline]
        self.assertEqual(events[:4], ["child_exit", "restart_scheduled",
                                      "child_start", "heartbeat_first"])

    def test_real_capture_and_hub(self):
        """test_real_capture_and_hub: latest sample and possible_gap."""
        lines = live_lines()
        write(os.path.join(self.dir, "light.log"),
              "\n".join(x for x in lines if "sensor=light" in x) + "\n")
        write(os.path.join(self.dir, "hub.log"),
              "\n".join(x for x in lines if "proc=hub" in x) + "\n")
        light, hub = self.follower("light"), self.follower("hub")
        light.poll()
        hub.poll()
        s = light.derived["sample"]
        self.assertEqual((s["seq"], s["value"], s["valid"]), (2, 628333, True))
        self.assertEqual(light.derived["boot_id"],
                         "3e976986-3435-4727-9f3b-84d7a7cb484c")
        self.assertEqual(light.derived["samples"], 2)
        self.assertIn("possible_gap", [e["event"] for e in self.timeline])

    def test_partial_line_waits_for_newline(self):
        """test_partial_line_waits_for_newline: no half-written line."""
        p = os.path.join(self.dir, "soil.log")
        write(p, "SIMULATED sensor=soil event=sample seq=1 valid=1 val")
        f = self.follower("soil")
        f.poll()
        self.assertEqual(f.line_count, 0)
        write(p, "ue=500 unit=raw_counts mono_ns=10\n", "a")
        f.poll()
        self.assertEqual(f.derived["sample"]["value"], 500)
        self.assertEqual(f.derived["sample"]["label"], "SIMULATED")

    def test_truncation_and_replacement_reset(self):
        """test_truncation_and_replacement_reset: read again from 0."""
        p = os.path.join(self.dir, "hub.log")
        write(p, "SIMULATED proc=hub event=heartbeat mono_ns=1\n" * 3)
        f = self.follower("hub")
        f.poll()
        self.assertEqual(f.line_count, 3)
        write(p, "SIMULATED proc=hub event=heartbeat mono_ns=2\n")  # shorter
        f.poll()
        self.assertEqual((f.truncations, f.line_count), (1, 1))
        os.replace(p, p + ".old")                                  # new inode
        write(p, "SIMULATED proc=hub event=exit mono_ns=3 status=0\n" * 2)
        f.poll()
        self.assertEqual(f.truncations, 2)
        self.assertEqual(f.line_count, 2)

    def test_missing_log(self):
        """test_missing_log: reported as missing, never as zero activity."""
        f = self.follower("light")
        f.poll()
        self.assertFalse(f.exists)
        self.assertEqual(f.error, "missing")
        self.assertIsNone(f.size)

    def test_read_cap_per_tick(self):
        """test_read_cap_per_tick: a big log is read over several ticks."""
        p = os.path.join(self.dir, "light.log")
        line = "SIMULATED sensor=light event=heartbeat mono_ns=5 " + "x" * 50
        n = (pmv.TICK_READ_CAP_BYTES // (len(line) + 1)) * 2 + 10
        write(p, (line + "\n") * n)
        f = self.follower("light")
        f.poll()
        self.assertTrue(f.catching_up)
        self.assertLessEqual(f.offset, pmv.TICK_READ_CAP_BYTES)
        for _ in range(3):
            f.poll()
        self.assertFalse(f.catching_up)
        self.assertEqual(f.line_count, n)
        self.assertEqual(len(f.lines), pmv.RING_LINES)

    def test_long_line_is_capped(self):
        """test_long_line_is_capped: kept lines are bounded."""
        p = os.path.join(self.dir, "hub.log")
        write(p, "SIMULATED proc=hub event=x mono_ns=1 " + "y" * 5000 + "\n")
        f = self.follower("hub")
        f.poll()
        self.assertEqual(len(f.lines[0]), pmv.LINE_CAP_CHARS)


class ReviewFixTest(unittest.TestCase):
    """ReviewFixTest: regressions for the fresh-context review's findings."""

    def setUp(self):
        """setUp: a fresh folder for each test."""
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        pmv._ABANDONED.clear()   # each test starts with no left-over dump

    def tearDown(self):
        """tearDown: remove the folder."""
        self.tmp.cleanup()

    def script(self, name, body):
        """script: an executable stand-in for storage-dump."""
        path = os.path.join(self.dir, name)
        write(path, "#!/bin/sh\n" + body + "\n")
        os.chmod(path, 0o755)
        return path

    def test_reset_forgets_that_sources_timeline(self):
        """test_reset_forgets_that_sources_timeline: no duplicate events."""
        timeline = pmv.collections.deque(maxlen=pmv.TIMELINE_MAX)
        p = os.path.join(self.dir, "supervisor.log")
        sup = [x for x in live_lines() if "process=supervisor" in x]
        write(p, "\n".join(sup) + "\n")
        other = {"source": "hub", "event": "exit", "mono_ns": 1,
                 "label": "SIMULATED", "fields": {}}
        timeline.append(other)
        f = pmv.LogFollower("supervisor", p, timeline)
        f.poll()
        n = len(timeline)
        os.replace(p, p + ".old")             # same lines, new inode
        write(p, "\n".join(sup) + "\n")
        f.poll()
        self.assertEqual(f.truncations, 1)
        self.assertEqual(len(timeline), n)    # replaced, not doubled
        self.assertIn(other, timeline)        # other sources kept

    def test_snapshot_cap_is_enforced(self):
        """test_snapshot_cap_is_enforced: huge reports, logs and tails."""
        timeline = pmv.collections.deque(maxlen=pmv.TIMELINE_MAX)
        followers = []
        for name in ("supervisor", "hub", "light", "soil"):
            p = os.path.join(self.dir, name + ".log")
            write(p, ("SIMULATED proc=x event=e mono_ns=1 " + "z" * 500
                      + "\n") * 300)
            f = pmv.LogFollower(name, p, timeline)
            f.poll()
            followers.append(f)
        soak = {"folders": [], "reports": [
            {"file": f"r{i}", "error": None, "summary": None,
             "stderr_bytes": 0, "mtime": 0,
             "lines": ["SIMULATED " + "q" * 390] * 165}
            for i in range(pmv.REPORTS_MAX)]}
        storage = {"files": [{"file": f"f{i}", "records_tail":
                              ["r" * pmv.LINE_CAP_CHARS] * 20}
                             for i in range(pmv.DUMP_FILES_MAX)]}

        class A:
            """A: the arguments build_snapshot reads."""
            service_unit, data_dir, home = "u", self.dir, self.dir
            light_interval_s, soil_interval_s = 10, 60
        text = pmv.build_snapshot(A, followers, timeline, storage, soak, 1)
        self.assertLessEqual(len(text.encode()), pmv.SNAPSHOT_CAP_BYTES)
        self.assertTrue(json.loads(text)["trimmed"])

    def test_silent_hang_hits_the_deadline(self):
        """test_silent_hang_hits_the_deadline: no output still times out."""
        dump = self.script("hang", "exec sleep 5")
        write(os.path.join(self.dir, "plant-1.log"), "")
        with mock.patch.object(pmv, "DUMP_DEADLINE_S", 1.0), \
                contextlib.redirect_stdout(io.StringIO()):
            t0 = time.monotonic()
            res = pmv.run_storage_dump(dump, self.dir)
        self.assertLess(time.monotonic() - t0, 3.0)
        self.assertEqual(res["files"][0]["error"], "timeout")
        self.assertIsNone(res["files"][0]["exit_status"])
        self.assertEqual(len(pmv._ABANDONED), 1)   # kept to be reaped

    def test_stop_request_ends_a_dump(self):
        """test_stop_request_ends_a_dump: SIGTERM is not held up."""
        dump = self.script("hang", "exec sleep 5")
        write(os.path.join(self.dir, "plant-1.log"), "")
        t0 = time.monotonic()
        with contextlib.redirect_stdout(io.StringIO()):
            res = pmv.run_storage_dump(
                dump, self.dir, lambda: time.monotonic() - t0 > 0.3)
        self.assertLess(time.monotonic() - t0, 2.5)
        self.assertEqual(res["files"][0]["error"], "stopped")

    def test_file_count_is_capped(self):
        """test_file_count_is_capped: only the newest files are dumped."""
        dump = self.script("ok", "echo 'SIMULATED summary records=0'")
        for i in range(pmv.DUMP_FILES_MAX + 2):
            write(os.path.join(self.dir, f"plant-{i:016d}.log"), "")
        res = pmv.run_storage_dump(dump, self.dir)
        self.assertEqual(len(res["files"]), pmv.DUMP_FILES_MAX)
        self.assertEqual(res["skipped_files"], 2)
        self.assertTrue(res["files"][-1]["file"].endswith(
            f"plant-{pmv.DUMP_FILES_MAX + 1:016d}.log"))
        self.assertEqual(res["files"][0]["summary"]["label"], "SIMULATED")

    def test_unreadable_data_dir_is_an_error(self):
        """test_unreadable_data_dir_is_an_error: not 'no storage file'."""
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            res = pmv.run_storage_dump("/bin/true",
                                       os.path.join(self.dir, "missing"))
        self.assertIn("No such file", res["error"])
        self.assertRegex(out.getvalue(), r"event=error mono_ns=\d+ what=storage_list ")

    def test_errors_are_logged_on_change_only(self):
        """test_errors_are_logged_on_change_only: one line per change."""
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            pmv.note_error("t:x", "boom")
            pmv.note_error("t:x", "boom")
            pmv.note_error("t:x", None)
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 2)
        self.assertRegex(lines[0], r'event=error mono_ns=\d+ what=t:x error="boom"$')
        self.assertRegex(lines[1], r"event=error_cleared mono_ns=\d+ what=t:x$")


class MichaelReviewTest(unittest.TestCase):
    """MichaelReviewTest: regressions for Michael's #41 review."""

    def setUp(self):
        """setUp: a fresh folder for each test."""
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        pmv._ABANDONED.clear()

    def tearDown(self):
        """tearDown: remove the folder."""
        self.tmp.cleanup()

    def script(self, name, body):
        """script: an executable stand-in for storage-dump."""
        path = os.path.join(self.dir, name)
        write(path, "#!/bin/sh\n" + body + "\n")
        os.chmod(path, 0o755)
        return path

    def test_slow_dump_does_not_delay_snapshots(self):
        """test_slow_dump_does_not_delay_snapshots: seq advances meanwhile."""
        for d in ("run", "data", "home", "out"):
            os.makedirs(os.path.join(self.dir, d))
        write(os.path.join(self.dir, "data", "plant-1.log"), "")
        dump = self.script("slow", "sleep 4\n"
                           "echo 'SIMULATED summary records=0 bad=0'")
        out = os.path.join(self.dir, "out", "snapshot.json")
        proc = subprocess.Popen(
            [sys.executable, "-I", SPEC.origin,
             "--run-dir", os.path.join(self.dir, "run"),
             "--data-dir", os.path.join(self.dir, "data"),
             "--home", os.path.join(self.dir, "home"), "--out", out,
             "--storage-dump", dump, "--interval-s", "1"],
            stdout=subprocess.DEVNULL)
        seen_running, seqs_while_running, done = False, set(), None
        try:
            end = time.monotonic() + 12
            while time.monotonic() < end and done is None:
                time.sleep(0.2)
                try:
                    with open(out, encoding="utf-8") as fh:
                        snap = json.load(fh)
                except (OSError, ValueError):
                    continue
                st = snap["storage"]
                if st["running"]:
                    seen_running = True
                    seqs_while_running.add(snap["seq"])
                elif st.get("files"):
                    done = st
        finally:
            proc.terminate()
            rc = proc.wait(timeout=10)
        self.assertEqual(rc, 0)
        self.assertTrue(seen_running)
        self.assertGreaterEqual(len(seqs_while_running), 3,
                                "snapshots stopped while storage-dump ran")
        self.assertIsNotNone(done, "the dump result never arrived")
        self.assertEqual(done["files"][0]["summary"]["records"], "0")

    def test_abandoned_dump_blocks_the_next_until_reaped(self):
        """test_abandoned_dump_blocks_the_next_until_reaped: at most one."""
        marker = os.path.join(self.dir, "hang")
        write(marker, "")
        dump = self.script("maybe", f'[ -e "{marker}" ] && exec sleep 2\n'
                           "echo 'SIMULATED summary records=0'")
        data = os.path.join(self.dir, "data")
        os.makedirs(data)
        write(os.path.join(data, "plant-1.log"), "")
        with mock.patch.object(pmv, "DUMP_DEADLINE_S", 0.5), \
                contextlib.redirect_stdout(io.StringIO()):
            first = pmv.run_storage_dump(dump, data)
            os.unlink(marker)
            second = pmv.run_storage_dump(dump, data)
            time.sleep(2.5)                       # the sleep ends
            third = pmv.run_storage_dump(dump, data)
        self.assertEqual(first["files"][0]["error"], "timeout")
        self.assertIn("still running", second["error"])
        self.assertEqual(second["files"], [])
        self.assertIsNone(third["error"])
        self.assertEqual(third["files"][0]["exit_status"], 0)
        self.assertEqual(pmv._ABANDONED, [])      # reaped

    def test_soak_list_error_is_logged(self):
        """test_soak_list_error_is_logged: not silently 'no reports'."""
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            res = pmv.soak_results(os.path.join(self.dir, "missing"))
        self.assertIn("No such file", res["error"])
        self.assertRegex(out.getvalue(), r"event=error mono_ns=\d+ what=soak_list ")

    def test_worker_failure_becomes_an_error_result(self):
        """test_worker_failure_becomes_an_error_result: thread never dies."""
        with mock.patch.object(pmv, "run_storage_dump",
                               side_effect=RuntimeError("boom")), \
                contextlib.redirect_stdout(io.StringIO()):
            w = pmv.DumpWorker("x", self.dir, lambda: False)
            self.assertTrue(w.start())
            w.join(5)
        v = w.view()
        self.assertFalse(v["running"])
        self.assertIn("boom", v["error"])


class HubStageTest(unittest.TestCase):
    """HubStageTest: accepted and stored come from different lines."""

    def test_accepted_then_synced(self):
        """test_accepted_then_synced: both records, then the sync range."""
        d = {}
        pmv.take_hub(d, "accepted", "SIMULATED", {
            "mono_ns": "10", "sensor": "light", "sequence": "41",
            "source_sequence": "7", "valid": "1"})
        self.assertEqual(d["accepted"]["light"]["sequence"], 41)
        self.assertNotIn("store_sync", d)
        pmv.take_hub(d, "store_sync", "SIMULATED", {
            "mono_ns": "20", "first_sequence": "30", "last_sequence": "41"})
        self.assertEqual(d["store_sync"]["last_sequence"], 41)
        pmv.take_hub(d, "hub_start", "SIMULATED", {"mono_ns": "30"})
        self.assertNotIn("accepted", d)

    def test_advice_band_passes_through_with_its_label(self):
        """test_advice_band_passes_through_with_its_label: the exporter
        copies the hub's soil band, median and provenance as written,
        computes nothing, keeps the line's label and time, and drops the
        advice when the hub restarts."""
        line = ("SIMULATED proc=hub event=advice mono_ns=120000000000"
                " trigger=timer advice=WATER uncalibrated=light_target,"
                "soil_dry_threshold soil_status=OK soil=DRY"
                " soil_median_counts=500 soil_readings_used=5"
                " soil_moisture_estimate_pct=29"
                " soil_moisture_band=NEEDS_WATER"
                " soil_moisture_refs=provisional"
                ' soil_moisture_note="Estimate: needs water (approximate)."')
        label, f = pmv.parse_line(line)
        d = {}
        pmv.take_hub(d, f["event"], pmv.label_class(label), f)
        adv = d["advice"]
        self.assertEqual(adv["label"], "SIMULATED")
        self.assertEqual(adv["mono_ns"], "120000000000")
        self.assertEqual(adv["soil_moisture_band"], "NEEDS_WATER")
        self.assertEqual(adv["soil_median_counts"], "500")
        self.assertEqual(adv["soil_moisture_refs"], "provisional")
        self.assertNotIn("soil_relative_moisture_pct", adv)
        pmv.take_hub(d, "hub_start", "SIMULATED", {"mono_ns": "130"})
        self.assertNotIn("advice", d)


class ReReviewTest(unittest.TestCase):
    """ReReviewTest: regressions for Michael's re-review of 6b77224."""

    def test_trimming_a_snapshot_keeps_the_worker_result(self):
        """test_trimming_a_snapshot_keeps_the_worker_result: view() copies."""
        w = pmv.DumpWorker("x", "/nonexistent", lambda: False)
        with w.lock:
            w.result = {"files": [{"file": "f0", "summary": {"records": "2"},
                                   "records_tail": ["SIMULATED r1",
                                                    "SIMULATED r2"]}],
                        "error": None, "skipped_files": 0, "ran_mono_ns": 1}
        snap = {"storage": w.view(), "soak": {"reports": []},
                "timeline": []}
        pmv.trim_everything(snap)                 # what an oversize tick does
        snap["storage"]["files"][0]["summary"]["records"] = "changed"
        self.assertEqual(snap["storage"]["files"][0]["records_tail"], [])
        again = w.view()
        self.assertEqual(again["files"][0]["records_tail"],
                         ["SIMULATED r1", "SIMULATED r2"])
        self.assertEqual(again["files"][0]["summary"], {"records": "2"})

    def test_note_error_logs_each_change_once_across_threads(self):
        """test_note_error_logs_each_change_once_across_threads: locked.

        The stand-in dict makes each get() read, then wait (up to 1 s) for a
        second thread to read too. Without a lock both threads read "no error
        yet" and both log; with the lock the second thread cannot reach the
        check until the first has updated the dict, so the wait times out.
        """
        meet = threading.Barrier(2)

        class Racy(dict):
            """Racy: a dict whose get() lines up two concurrent callers."""
            def get(self, *a):
                """get: read, then wait for a second caller to read too."""
                value = super().get(*a)
                try:
                    meet.wait(timeout=1.0)
                except threading.BrokenBarrierError:
                    pass
                return value
        out = io.StringIO()
        with mock.patch.object(pmv, "_LAST_ERRORS", Racy()), \
                contextlib.redirect_stdout(out):
            ts = [threading.Thread(target=pmv.note_error,
                                   args=("storage_dump", "same error"))
                  for _ in range(2)]
            for t in ts:
                t.start()
            for t in ts:
                t.join()
        self.assertEqual(out.getvalue().count("event=error "), 1)

    def test_note_error_does_not_log_under_the_lock(self):
        """test_note_error_does_not_log_under_the_lock: slow I/O is outside."""
        pmv._LAST_ERRORS.clear()
        held = []
        with mock.patch.object(pmv, "log_event",
                               lambda *a, **k: held.append(
                                   pmv._ERRORS_LOCK.locked())):
            pmv.note_error("io", "e1")
            pmv.note_error("io", None)
        self.assertEqual(held, [False, False])
        pmv._LAST_ERRORS.clear()


class PiTimingFixTest(unittest.TestCase):
    """PiTimingFixTest: regressions for the failed Pi timing run (#41)."""

    def setUp(self):
        """setUp: a fresh folder for each test."""
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        pmv._ABANDONED.clear()

    def tearDown(self):
        """tearDown: remove the folder."""
        self.tmp.cleanup()

    def big_log(self, name, mib):
        """big_log: a SIMULATED capture log of about `mib` MiB."""
        path = os.path.join(self.dir, name + ".log")
        line = ("SIMULATED proc=light event=sample mono_ns=1 lux=5.0 "
                "valid=1 i2c_status=ok " + "x" * 40 + "\n")
        write(path, line * (mib * 2**20 // len(line) + 1))
        return path

    def test_poll_stops_after_one_chunk_past_the_deadline(self):
        """test_poll_stops_after_one_chunk_past_the_deadline: time-bounded."""
        f = pmv.LogFollower("light", self.big_log("light", 2),
                            collections.deque(maxlen=10))
        f.poll(time.monotonic() - 1)              # deadline already passed
        self.assertEqual(f.offset, pmv.READ_CHUNK_BYTES)
        self.assertTrue(f.catching_up)
        f.poll(None)                              # no time bound: byte cap
        self.assertEqual(f.offset,
                         pmv.READ_CHUNK_BYTES + pmv.TICK_READ_CAP_BYTES)

    def test_slow_parsing_cannot_stretch_a_tick(self):
        """test_slow_parsing_cannot_stretch_a_tick: work stops at the budget.

        Parsing is slowed to 50 ms per 64 KiB chunk (a throttled, slower
        CPU). Without the time bound, 4 logs x 16 chunks take about 3.2 s.
        """
        tl = collections.deque(maxlen=10)
        fs = [pmv.LogFollower(n, self.big_log(n, 1), tl)
              for n in ("supervisor", "hub", "light", "soil")]
        real_feed = pmv.LogFollower.feed

        def slow_feed(follower, chunk):
            """slow_feed: the real feed after a fixed delay."""
            time.sleep(0.05)
            real_feed(follower, chunk)
        with mock.patch.object(pmv.LogFollower, "feed", slow_feed):
            start = time.monotonic()
            pmv.poll_followers(fs, start + 0.3, 0)
            elapsed = time.monotonic() - start
        self.assertLess(elapsed, 2.0)   # about 0.5 s; 3.2 s without the bound
        self.assertTrue(all(f.offset >= pmv.READ_CHUNK_BYTES for f in fs),
                        "every log must make progress each tick")
        self.assertTrue(any(f.catching_up for f in fs))

    def test_missing_log_does_not_block_dumps(self):
        """test_missing_log_does_not_block_dumps: catching_up is cleared."""
        path = self.big_log("light", 2)
        f = pmv.LogFollower("light", path, collections.deque(maxlen=10))
        f.poll(time.monotonic() - 1)              # one chunk: catching up
        self.assertTrue(f.catching_up)
        os.unlink(path)
        f.poll(None)
        self.assertFalse(f.exists)
        self.assertFalse(f.catching_up)

    def test_unreadable_log_does_not_block_dumps(self):
        """test_unreadable_log_does_not_block_dumps: open errors clear it."""
        path = self.big_log("soil", 2)
        f = pmv.LogFollower("soil", path, collections.deque(maxlen=10))
        f.poll(time.monotonic() - 1)
        self.assertTrue(f.catching_up)
        with mock.patch.object(pmv.os, "open",
                               side_effect=PermissionError(13, "denied")):
            f.poll(None)
        self.assertIn("open:", f.error)
        self.assertFalse(f.catching_up)

    def test_rotation_starts_with_a_different_log(self):
        """test_rotation_starts_with_a_different_log: no log is starved."""
        order = []
        tl = collections.deque(maxlen=10)
        fs = [pmv.LogFollower(n, os.path.join(self.dir, n), tl)
              for n in ("a", "b", "c")]
        with mock.patch.object(pmv.LogFollower, "poll",
                               lambda f, d: order.append(f.source)):
            pmv.poll_followers(fs, 0, 1)
            pmv.poll_followers(fs, 0, 2)
        self.assertEqual(order, ["b", "c", "a", "c", "a", "b"])

    def test_no_dump_while_logs_catch_up(self):
        """test_no_dump_while_logs_catch_up: dump waits for catch-up."""
        run = os.path.join(self.dir, "run")
        data = os.path.join(self.dir, "data")
        for d in (run, data, os.path.join(self.dir, "home")):
            os.makedirs(d)
        os.rename(self.big_log("hub", 5), os.path.join(run, "hub.log"))
        write(os.path.join(data, "plant-1.log"), "")
        dump = os.path.join(self.dir, "dump")
        write(dump, "#!/bin/sh\necho 'SIMULATED summary records=0 bad=0'\n")
        os.chmod(dump, 0o755)
        out = os.path.join(self.dir, "snapshot.json")
        proc = subprocess.Popen(
            [sys.executable, "-I", SPEC.origin, "--run-dir", run,
             "--data-dir", data, "--home", os.path.join(self.dir, "home"),
             "--out", out, "--storage-dump", dump, "--interval-s", "1"],
            stdout=subprocess.DEVNULL)
        during, after = [], None
        try:
            end = time.monotonic() + 20
            while time.monotonic() < end and after is None:
                time.sleep(0.2)
                try:
                    with open(out, encoding="utf-8") as fh:
                        snap = json.load(fh)
                except (OSError, ValueError):
                    continue
                if snap["logs"]["hub"]["catching_up"]:
                    during.append(snap["storage"])
                elif snap["storage"].get("files") is not None:
                    after = snap["storage"]
        finally:
            proc.terminate()
            rc = proc.wait(timeout=10)
        self.assertEqual(rc, 0)
        self.assertGreaterEqual(len(during), 2, "catch-up was too short to test")
        for st in during:
            self.assertFalse(st["running"])
            self.assertIsNone(st["files"])
        self.assertTrue(any(st["deferred_for_catch_up"] for st in during),
                        "the deferral is not visible in the snapshot")
        self.assertIsNotNone(after, "the dump never ran after catch-up")

    def test_log_event_writes_each_line_in_one_write(self):
        """test_log_event_writes_each_line_in_one_write: lines never merge."""
        writes = []

        class Out:
            """Out: a stdout stand-in that records each write."""
            def write(self, text):
                """write: record one write."""
                writes.append(text)

            def flush(self):
                """flush: nothing to do."""
        with mock.patch.object(pmv.sys, "stdout", Out()):
            pmv.log_event("UNKNOWN", "dump_done", files=1, child_maxrss_kib=5)
        self.assertEqual(len(writes), 1)
        self.assertTrue(writes[0].endswith("child_maxrss_kib=5\n"))

    def test_usage_fields(self):
        """test_usage_fields: CPU and peak memory without a memory cgroup."""
        u = pmv.usage_fields()
        self.assertEqual(set(u), {"cpu_ms", "maxrss_kib", "child_cpu_ms",
                                  "child_maxrss_kib"})
        self.assertTrue(all(isinstance(v, int) for v in u.values()))
        self.assertGreater(u["maxrss_kib"], 1024)


class TimingCheckTest(unittest.TestCase):
    """TimingCheckTest: the pure analysis of tools/pi_timing_check.py."""

    @classmethod
    def setUpClass(cls):
        """setUpClass: load the checker as a module."""
        spec = importlib.util.spec_from_file_location(
            "pi_timing_check", os.path.join(ROOT, "tools", "pi_timing_check.py"))
        cls.tc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.tc)

    @staticmethod
    def snap(seq, running=False, catching=False, files=None):
        """snap: a minimal SIMULATED snapshot."""
        return {"seq": seq, "logs": {"hub": {"catching_up": catching,
                                             "exists": True, "size": 10,
                                             "offset": 5 if catching else 10,
                                             "error": None}},
                "storage": {"running": running, "files": files or []}}

    def test_gaps_dumps_and_catch_up(self):
        """test_gaps_dumps_and_catch_up: one dump run, one long gap."""
        s = 10**9
        samples = [(0 * s, self.snap(1, catching=True)),
                   (5 * s, self.snap(2)),
                   (6 * s, self.snap(2, running=True)),
                   (10 * s, self.snap(3, running=True)),
                   (15 * s, self.snap(4, running=True)),
                   (16 * s, self.snap(4, files=[{"duration_s": 4.5},
                                                {"duration_s": 5.0}])),
                   (40 * s, self.snap(5))]
        a = self.tc.analyse(samples)
        self.assertEqual(a["caught_up_ns"], 5 * s)
        self.assertEqual(a["max_seq_gap_s"], 25.0)      # 15 s -> 40 s
        self.assertEqual(a["seq_changes_while_dumping"], 2)
        self.assertEqual(a["dump_runs"], [(10.0, 9.5)])

    def test_missing_or_empty_log_is_not_caught_up(self):
        """test_missing_or_empty_log_is_not_caught_up: no trivial pass."""
        missing = self.snap(1)
        missing["logs"]["hub"].update(exists=False, size=None)
        empty = self.snap(2)
        empty["logs"]["hub"]["size"] = 0
        a = self.tc.analyse([(0, missing), (10**9, empty)])
        self.assertIsNone(a["caught_up_ns"])

    def test_dump_error_in_an_earlier_snapshot_is_reported(self):
        """test_dump_error_in_an_earlier_snapshot_is_reported: not only last.

        The desktop emulation (CPUQuota=1%) had a timeout in the first dump
        and a clean last one; the old check judged only the last snapshot.
        """
        s = 10**9
        bad = [{"file": "plant-1.log", "error": "timeout", "exit_status": None}]
        good = [{"file": "plant-1.log", "error": None, "exit_status": 0}]
        a = self.tc.analyse([(0, self.snap(1, files=bad)),
                             (5 * s, self.snap(2, files=good))])
        self.assertEqual(a["dump_errors"], [("plant-1.log", "timeout", None)])

    def test_heartbeat_max_and_proc_memory(self):
        """test_heartbeat_max_and_proc_memory: memory without a memory cgroup."""
        events = [("heartbeat", 1, "LIVE proc=view event=heartbeat mono_ns=1 "
                                   "seq=1 child_maxrss_kib=900"),
                  ("heartbeat", 2, "LIVE proc=view event=heartbeat mono_ns=2 "
                                   "seq=2 child_maxrss_kib=1200"),
                  ("error", 3, "UNKNOWN proc=view event=error child_maxrss_kib=9")]
        self.assertEqual(self.tc.heartbeat_max(events, "child_maxrss_kib"), 1200)
        late = events + [("dump_done", 4, "UNKNOWN proc=view event=dump_done "
                                          "mono_ns=4 child_maxrss_kib=1500")]
        self.assertEqual(self.tc.heartbeat_max(late, "child_maxrss_kib"), 1500)
        self.assertIsNone(self.tc.heartbeat_max([], "child_maxrss_kib"))
        mem = self.tc.proc_memory_kib(os.getpid())
        self.assertGreater(mem["VmHWM"], 1024)
        self.assertEqual(self.tc.proc_memory_kib(2**22 + 7), {})

    def test_read_error_is_not_caught_up(self):
        """test_read_error_is_not_caught_up: an unread log cannot pass."""
        broken = self.snap(1)
        broken["logs"]["hub"].update(error="read: I/O error (errno 5)",
                                     offset=4)
        self.assertIsNone(self.tc.analyse([(0, broken)])["caught_up_ns"])

    def test_open_gap_at_the_end_counts(self):
        """test_open_gap_at_the_end_counts: a stalled exporter is caught."""
        s = 10**9
        a = self.tc.analyse([(0, self.snap(7)), (30 * s, self.snap(7))])
        self.assertEqual(a["max_seq_gap_s"], 30.0)
        self.assertEqual(a["dump_runs"], [])


class SnapshotTest(unittest.TestCase):
    """SnapshotTest: labels, size cap and the atomic write."""

    def test_overall_label(self):
        """test_overall_label: LIVE, SIMULATED, MIXED or UNKNOWN."""
        class F:
            """F: a stand-in follower with label counts only."""
            def __init__(self, live, sim):
                self.labels = {"LIVE": live, "SIMULATED": sim}
        self.assertEqual(pmv.overall_label([F(0, 0)]), "UNKNOWN")
        self.assertEqual(pmv.overall_label([F(3, 0)]), "LIVE")
        self.assertEqual(pmv.overall_label([F(0, 2)]), "SIMULATED")
        self.assertEqual(pmv.overall_label([F(1, 0), F(0, 1)]), "MIXED")

    def test_write_snapshot_mode_and_atomic(self):
        """test_write_snapshot_mode_and_atomic: 0640, no temp left over."""
        with tempfile.TemporaryDirectory() as d:
            old = os.umask(0o022)
            try:
                p = os.path.join(d, "snapshot.json")
                pmv.write_snapshot(p, '{"a":1}')
                pmv.write_snapshot(p, '{"a":2}')
            finally:
                os.umask(old)
            self.assertEqual(stat.S_IMODE(os.stat(p).st_mode), 0o640)
            self.assertEqual(os.listdir(d), ["snapshot.json"])
            with open(p, encoding="utf-8") as fh:
                self.assertEqual(json.load(fh), {"a": 2})


class EndToEndTest(unittest.TestCase):
    """EndToEndTest: one full tick against a stand-in product folder."""

    def setUp(self):
        """setUp: product folders, logs, a soak report and a fake dumper."""
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        self.run_dir = os.path.join(t, "product", "run")
        self.data_dir = os.path.join(t, "product", "data")
        self.home = os.path.join(t, "home")
        self.out = os.path.join(t, "out")
        for d in (self.run_dir, self.data_dir, self.home, self.out):
            os.makedirs(d)
        lines = live_lines()
        for name, key in (("supervisor", "process=supervisor"),
                          ("hub", "proc=hub"), ("light", "sensor=light")):
            write(os.path.join(self.run_dir, name + ".log"),
                  "\n".join(x for x in lines if key in x) + "\n")
        write(os.path.join(self.data_dir, "plant-0000000000000001.log"), "")
        write(os.path.join(self.data_dir, "hub.lock"), "")
        os.makedirs(os.path.join(self.home, "soak-20261204-173359"))
        write(os.path.join(self.home, "soak-20261204-173359-report.txt"),
              "SIMULATED report=summary findings=2\n")
        write(os.path.join(self.home, "soak-20261204-173359-report.stderr"),
              "")
        self.dump = os.path.join(t, "fake-storage-dump")
        write(self.dump, "#!/bin/sh\n"
              "echo 'SIMULATED record=0 type=START sequence=1 valid=1'\n"
              "echo 'SIMULATED record=1 type=light sequence=2 valid=1'\n"
              "echo 'SIMULATED summary records=2 simulated_records=2 "
              "start=1 light=1 soil=0 bad=0 tail_bytes=0'\n")
        os.chmod(self.dump, 0o755)
        for root in (os.path.join(t, "product"),):
            for d, dirs, files in os.walk(root):
                os.chmod(d, 0o700)
                for name in files:
                    fp = os.path.join(d, name)
                    os.chmod(fp, 0o600)
                    st = os.stat(fp)   # atime older than mtime: any plain
                    os.utime(fp, ns=(st.st_mtime_ns - 10**12,  # read would
                                     st.st_mtime_ns))          # update it
        self.product = os.path.join(t, "product")

    def tearDown(self):
        """tearDown: remove everything."""
        self.tmp.cleanup()

    def test_once_reads_everything_and_changes_nothing(self):
        """test_once_reads_everything_and_changes_nothing."""
        before = tree_state(self.product)
        out = os.path.join(self.out, "snapshot.json")
        rc = pmv.main(["--run-dir", self.run_dir, "--data-dir", self.data_dir,
                       "--home", self.home, "--out", out,
                       "--storage-dump", self.dump, "--once",
                       "--service-unit", "plant-monitor@test.service"])
        self.assertEqual(rc, 0)
        self.assertEqual(tree_state(self.product), before,
                         "the exporter changed a product file or its atime")
        with open(out, encoding="utf-8") as fh:
            snap = json.load(fh)
        self.assertEqual(snap["label"], "LIVE")
        self.assertEqual(snap["logs"]["soil"]["error"], "missing")
        self.assertEqual(snap["logs"]["light"]["state"]["sample"]["seq"], 2)
        self.assertEqual(snap["storage"]["files"][0]["summary"]["records"],
                         "2")
        self.assertEqual(snap["storage"]["files"][0]["exit_status"], 0)
        self.assertEqual(snap["soak"]["folders"], ["soak-20261204-173359"])
        self.assertEqual(snap["soak"]["reports"][0]["summary"]["findings"],
                         "2")
        self.assertEqual(snap["soak"]["reports"][0]["stderr_bytes"], 0)
        self.assertLessEqual(os.path.getsize(out), pmv.SNAPSHOT_CAP_BYTES)

    def test_usage_error_exits_2(self):
        """test_usage_error_exits_2: argparse usage errors."""
        with self.assertRaises(SystemExit) as cm:
            pmv.parse_args(["--run-dir", "x"])
        self.assertEqual(cm.exception.code, 2)

    def test_sigterm_exits_0(self):
        """test_sigterm_exits_0: a running exporter stops cleanly."""
        out = os.path.join(self.out, "snapshot.json")
        proc = subprocess.Popen(
            [sys.executable, "-I", SPEC.origin, "--run-dir", self.run_dir,
             "--data-dir", self.data_dir, "--home", self.home, "--out", out,
             "--storage-dump", self.dump, "--interval-s", "1"],
            stdout=subprocess.PIPE, text=True)
        first = proc.stdout.readline()
        heartbeat = proc.stdout.readline()
        proc.terminate()
        rest, _ = proc.communicate(timeout=10)
        self.assertEqual(proc.returncode, 0)
        self.assertIn("event=start", first)
        self.assertIn("event=heartbeat", heartbeat)   # within the first tick
        self.assertRegex(rest, r"event=exit mono_ns=\d+ status=0 signal=15")

    def test_real_storage_dump_if_built(self):
        """test_real_storage_dump_if_built: the project's own decoder."""
        real = os.path.join(ROOT, "build", "storage-dump")
        if not os.access(real, os.X_OK):
            self.skipTest("build/storage-dump not built")
        res = pmv.run_storage_dump(real, self.data_dir)
        f = res["files"][0]
        self.assertEqual(f["summary"]["label"], "NO_RECORDS")
        self.assertEqual(f["exit_status"], 1)   # an empty file fails its check


if __name__ == "__main__":
    unittest.main()
