# M4 supervisor heartbeat follow-up: fresh-context agent review

**Change reviewed (round 1):** supervisor-side hang detection with
heartbeat contract v1 (then proposed), a "degraded child" log, and a
systemd unit (then proposed).
- New files: `include/ipc/heartbeat.h`, `src/ipc/heartbeat.c`,
  `tests/test_heartbeat.c`, `deploy/systemd/plant-monitor@.service` and
  `deploy/systemd/README.md`.
- Changed: `Makefile`, `include/supervisor/supervisor.h`,
  `include/supervisor/supervisor_linux.h`, `src/supervisor/supervisor.c`,
  `src/supervisor/supervisor_linux.c`, `tests/fake_child.c`,
  `tests/test_supervisor.c` and `tests/test_supervisor_linux.c`.
- Based on `be63817` (PR #32, branch `jesse/supervisor-core`), in a separate
  branch `jesse/supervisor-heartbeat`.

**Status of the contract:** proposed on #32, then **agreed by Michael on
#32 on 2026-12-03** (issue comment 7391333085), after round 1. The
agreement also covers the restart backoff, the degraded/recovered logging
(the refused-log policy) and the systemd setup. At round 1, capture and the
hub were unchanged. The capture sender was added after the agreement and
is reviewed in round 2 below. The hub sender is Michael's part.

**Reviewer:** one fresh-context Claude Code subagent with no session history.
- It received the contract, the requirements, the safety rules for this
  desktop (never open `/dev/i2c-*`, no `plant-hub`, `plant-capture --help`
  only, no systemd unit started) and read-only instructions.
- It built and ran its experiments only in its own temporary copy.
- It reviewed the tree **before** the fixes below.

**Date:** 2026-12-03. **Machine:** Jesse's Ubuntu desktop (x86-64, Linux
7.0.0-44-generic, GCC 15.2.0, systemd 259), **not the Pi**.

This agent review does not replace Michael's review.

## Verdict

**No blockers.** Four should-fix items and ten nits, handled below. The
reviewer's own runs in its copy (`make`, `make test`, `make asan`,
`make memcheck`, 5 sequential and 56 parallel runs of the process test, and
`systemd-analyze verify` on a copy) all exited 0, with 88 of 88 Valgrind
summaries clean.

## Findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| S1 | `child_recovered` was only checked when the loop woke for another reason. A degraded child whose run passed `reset_after_ns` and ended before the next wake had its degraded flag cleared silently. With the 10 s supervisor heartbeat, runs of 300–310 s hit this. The reviewer showed it by running `test_degraded` with a 2 s heartbeat: no `child_recovered`. | **Fixed, two ways.** `next_wake` wakes at `started + reset_after_ns` for a running degraded child. `after_end` logs `child_recovered` (with "logged at the end of the run") if the reset happens when the run ends. `test_degraded` now runs with a 2 s heartbeat. |
| S2 | No test showed that a hang deadline wakes the loop. With that wake removed, the whole suite passed, because the 200 ms supervisor heartbeat fell inside the tests' 300 ms slack. In production, detection would be up to 10 s late. | **Fixed** (the author's own mutation run found the same gap). `test_hb_never` and `test_hb_silent` now use a 5 s supervisor heartbeat, so only the deadline can wake the loop in time. |
| S3 | `StandardOutput=append:` inside a `StateDirectory`. systemd opens that file as root before the program starts, so it would be root-owned, and possibly opened before the folder exists on a fresh Pi (reasoned, not run). | **Fixed.** `ExecStart` is now `sh -c 'true >>LOG \|\| exit 1; exec plant-supervisor … >>LOG 2>&1'`. The log is opened as the user after the folder exists, and the supervisor stays the main process. `true … \|\| exit 1` keeps an unwritable log at exit 1 (retried), because dash's own status for a failed redirection on `exec` is 2, which would block restarts. A desktop test from an absent state folder confirmed the ownership (below). |
| S4 | `KillMode=mixed` when the supervisor dies unexpectedly: the README described only the requested stop. The hub might be SIGKILLed before it finishes writing (reasoned). | **Documented and moved to the Pi tests.** On the desktop, every old fake child got SIGTERM and exited at once after the supervisor was SIGKILLed, so a slow child was not exercised. README Pi test 4 now checks the old hub's end and runs `storage-dump` after `kill -9`. |
| N1 | Comments said a hub refusing its log "keeps being retried", but the hub runs `:once`, so it is never retried today. | **Fixed:** the comments now say that applies only once `:once` is dropped. |
| N2 | `heartbeat_pipe_closed` was also logged at ordinary exits and stops, because end-of-file is read before `waitpid` sees the exit. This is noise for soak analysis. | **Fixed:** the line is removed. `child_hung` now carries `pipe_open=0\|1`, and `test_hb_closed` checks `pipe_open=0`. |
| N3 | A stop request during a hang sends a second SIGTERM and replaces the hang's SIGKILL deadline with the stop phase's. | **Kept and documented** in `supervisor_linux.h`. The classification is right, as `test_hb_stop_while_hung` shows, and the total is bounded by the stop timeouts. |
| N4 | A hung `:last` child during stop phase 1 gets no SIGKILL until phase 2. | **Kept:** bounded by about 25 s, under `TimeoutStopSec=45s`. |
| N5 | The heartbeat line's `degraded=` counted children that had since given up. | **Fixed:** given-up children are not counted. |
| N6 | The `report_fd == 3` move in `child_exec` looks unreachable (the parent's lock/dir fds hold 3) and is untested. | **Kept** as a defensive step. It costs one comparison. |
| N7 | `t.hb_first_ns = 0;` before `fast_timing` was a dead store. | **Fixed** (removed). |
| N8 | The `main` comment had ended up above `proc_fds`. | **Fixed.** |
| N9 | The unit is a template, but its paths are fixed, so two instances would fight over the lock. | **Documented:** one instance only (unit and README). |
| N10 | `docs/design.md` still says end-of-file means the child exited, and names `poll`. | **Left for Michael**, as before: his PRs edit that file. Listed as open in the coordination message. |

## Found by the author outside the review

- **A test with the wrong reference time.** `test_hb_never` compared the hang time with the `child_start` line's time, but the deadline was counted from the loop's clock reading before `fork`. **Fixed in the code:** the first deadline now starts once `execv` has succeeded, so fork and exec time is not taken from the child. The absolute deadlines are logged (`due_mono_ns`, `next_due_mono_ns`), and the tests compare against them.
- **A flaky descriptor check.** The fd count in `test_hb_silent` was taken while a spawn's report pipe could be open, or the read end already closed. The mutation run exposed this: two unrelated mutations were "killed" by it. It now measures in a steady state (just after a run's first heartbeat) in runs 1 and 3, and waits for the third hung **exit** before stopping.
- **A missing negative check.** Removing the 10-line cap on malformed logging survived mutation. `test_hb_malformed` now runs its child once (`:once`) and requires exactly 10 lines.

- **A timing assertion that failed under Valgrind (found after the
  commit, while checking the merge of #32's fixes).** `test_hb_kill`
  required SIGKILL at least 300 ms after the `child_hung` line's
  `mono_ns`. The code counts the stop timeout from the detection time,
  and the line's `mono_ns` is read later, when the line is written. Under
  Valgrind that gap made a correct kill look early (`make memcheck`
  aborted once at that assertion). **Fixed:** `child_hung` now logs
  `detected_mono_ns` and `kill_due_mono_ns`. The test requires the kill
  deadline to be exactly detection + 300 ms, and the SIGKILL to come at
  or after it (and within 300 ms).

## Round 2: the capture sender and the round 1 fixes

**Reviewer:** a new fresh-context subagent, with the same safety rules. It
could also run `test-capture-sim` after checking for itself (with `nm`,
`strings` and disassembly) that it cannot reach `/dev/i2c`. It reviewed a
copy taken at 14:01. The `countexit` mode, `test_degraded_gave_up` and the
"logged during the run" assertion were added after that and were not run
by it.

**Verdict: no blockers.** In its copy, `make`, `make test`, `make asan` and
`make memcheck` exited 0, with 90 of 90 Valgrind summaries clean. The
process test passed 5 sequential runs and 4 parallel runs under CPU load.
It caught 12 of 13 sender and parser mutations; the survivor is described
below.

| # | Finding | Handling |
|---|---|---|
| R2-S1 | `--tick-ms` may be up to 3,600,000, but one heartbeat is sent per tick and the supervisor's deadline is 30 s. The reviewer ran `test-capture-sim --tick-ms 120000` under the real supervisor: it was found hung 30 s after its first heartbeat and restarted. | **Fixed.** With `--heartbeat-fd`, `--tick-ms` must be at most 20000 (`CAPTURE_ARGS_HB_TICK_MS_MAX`), which leaves a third of the deadline for overruns. It is a usage error (exit 2), shown in the usage text and tested at 20000 and 20001. Without `--heartbeat-fd`, nothing changes. |
| R2-S2 | `docs/design.md:51` still says the format must be agreed before it is implemented. | **Left for Michael** (his PRs edit that file); listed as open on #32. |
| R2-N1 | The `capture_main.c` comment says the tests never build it. | **Fixed:** it now names `test-capture-sim`. |
| R2-N2 | A write seam that fails without setting errno would count as success. | **Fixed:** it becomes EIO. A tested case was added. |
| R2-N3 | A read-only fd printed "Invalid argument". | **Fixed:** it now says "not open for writing". |
| R2-N4 | A hand run with `3>&1` would set O_NONBLOCK on stdout. | **Documented** in the usage text ("Give it only a pipe"). |
| R2-N5 | Lines over 79 characters. | **Fixed**, except the unit's `ExecStart` continuation line. |
| R2-M | Removing the `capture_hb_pipe_prepare_fd` call from `capture_main` survives, because the supervisor already sets O_NONBLOCK. | **Kept.** It guards hand runs only; the reviewer checked both refusals by hand (exit 1). |

## Test-environment fix: the suite under `nohup` (separate from the deadline fix)

**Not a supervisor bug, and production code is unchanged.** One check run
was started with `nohup setsid ...` so that it would survive a dropped SSH
session. `nohup` sets SIGHUP to ignored, and every child inherits that.
The supervisor deliberately keeps an inherited ignored SIGHUP (that is how
it runs under `nohup`), but the test's supervisor process P never set
SIGHUP itself, so `test_sighup`'s stop case depended on how the suite was
launched: its SIGHUP did not stop P, and the test aborted at
`tests/test_supervisor_linux.c:1431` in `make test`, `make asan` and
`make memcheck`. Confirmed with the same binary: it failed under `nohup`
and passed when run plainly.

**Fixed in the tests only:**
- `p_signal_start` (in `start_sup`, before P runs the supervisor) sets a
  controlled signal state: SIGHUP to SIG_DFL (SIG_IGN only when a test
  asks for it), SIGINT, SIGTERM, SIGCHLD and SIGPIPE to SIG_DFL, and an
  explicit mask (empty, or only SIGTERM for
  `test_term_blocked_at_start`).
- `test_sighup` is split: `test_sighup_stop` (SIG_DFL start, SIGHUP is an
  ordered stop) and `test_sighup_inherited_ignore` (P starts with SIG_IGN,
  as under `nohup`, and keeps supervising after SIGHUP).
- **Other inherited-signal assumptions checked:** the supervisor installs
  its own SIGINT, SIGTERM, SIGCHLD and SIGPIPE handlers and resets them
  for its children, so inherited dispositions of those did not matter.
  The signal mask did: a child gets the supervisor's inherited mask minus
  SIGTERM, so a suite launched with SIGINT or SIGCHLD blocked would have
  failed the fake child's `blocked=` report. That is now controlled too.
- Nothing is skipped under `nohup`.

## Mutation testing of the supervisor side (desktop, scratch copies)

Each mutation changes one rule in `src/supervisor/supervisor_linux.c`, and
`test_supervisor_linux` must fail.
- **Run 1, 12/14 caught.** The two survivors were the malformed-log cap
  and the deadline wakeup. Both are now tested: S2 above, and
  `test_hb_malformed` requires exactly 10 lines. Two of the "catches" were
  the flaky descriptor check, which has been fixed.
- **Run 2, 13/17 caught.** Three new mutations were added for the round 1
  fixes. The survivors were the two redundant recovery paths, each alone,
  and the degraded count including given-up children.
- **Since run 2:**
  - `test_degraded` requires the recovery to be logged *during* the run,
    which pins the wakeup path;
  - `test_degraded_gave_up` (fake child mode `countexit`) checks that a
    given-up child is not counted as degraded.

  A targeted re-run catches 3 of those 4.
- **Remaining survivor:** "recovery at the end of a run not logged". That
  path is a fallback for a missed wakeup, which no test can force without
  injecting one. It is **not covered by a test**.

## Evidence after the fixes (desktop only)

See the PROMPTLOG episode for the final command results. In brief:
`make`, `make test`, `make asan` and `make memcheck`, repeated process
tests, the mutation run, `systemd-analyze verify`, and a SIMULATED
`systemd --user` test generated from the unit file. No Pi, live-sensor or
soak result is claimed.
## Round 3: Michael's review of #33, and an audit for restart loops and repeated logging

**Michael's review** (CHANGES_REQUESTED on #33, 2026-12-03 23:03 UTC) asked for two fixes. Both are done:
1. **An invalid `--heartbeat-fd` exits 2,** a configuration error that `plant-supervisor` never restarts. Before, it exited 1. The new `capture_hb_pipe_prepare_exit_status` (`src/capture_hb_pipe.c`) maps EBADF (not open) and EINVAL (not open for writing) to 2, and any other failed `fcntl` on a valid descriptor to 1. `src/capture_main.c` uses it. Heartbeat pipe failures while running (EPIPE, other errors, a short write) still end the run with exit 1, which is retried with backoff.
2. **`heartbeat_pipe_full` and `heartbeat_pipe_failed` carry `mono_ns`,** the monotonic time read for that heartbeat. If that read failed, the line says `mono_ns=none` and ends with `mono_errno=<e>`, as the capture log does (`print_ns` in `src/sensors/capture_log.c`). No time is invented. A successful read that returns a negative time counts as ERANGE.

**Regression tests:**
- `tests/test_capture_hb_pipe.c`:
  - `test_write_errors` now requires `mono_ns=<n>` and no `mono_errno` on every pipe line;
  - `test_pipe_event_clock_failure` checks both events with a failed clock read: `mono_ns=none`, a trailing `mono_errno=22`, and the fake clock's time absent;
  - `test_prepare_exit_status` checks the mapping and the real closed and read-only descriptors;
  - `test_real_pipe` requires `mono_ns`.
- `tests/test_supervisor_linux.c` `test_capture_hb_exit_codes` runs the real `plant-capture` main (`test-capture-sim`, fake I2C, SIMULATED):
  - a closed fd 9 → exit 2;
  - the read end of a pipe → exit 2;
  - a pipe with no reader → exit 1, with `heartbeat_pipe_failed ... mono_ns=<n> ... errno=32`.

### Audit findings
| # | Area | Finding | Handling |
|---|---|---|---|
| A1 | Malformed-heartbeat floods | **Bug in #33, fixed.** `read_heartbeat` (`src/supervisor/supervisor_linux.c`) read until EAGAIN, and stop signals are unblocked only inside `pselect`. A child, or a descendant holding the inherited write end, that writes faster than the supervisor reads could keep the loop away from its stop, deadline and reap checks. **Reproduced on the desktop:** with `plant-supervisor` slowed by Valgrind and a fake child flooding malformed messages (`beat light magic,loop`), SIGTERM was ignored for over 61 s, and no `child_hung` or periodic heartbeat line was logged. On the Pi, systemd would SIGKILL it after `TimeoutStopSec=45s`. | Reads are now capped: 16 reads (4 KiB, 256 messages) per pass for a running child; the rest is read on the next pass. Draining an ended child's pipe stops after 1024 reads (more than a full 64 KiB pipe), and `heartbeat_drain_capped` is logged. `read` is now part of the `supervisor_sys` seam. `test_hb_read_flood` uses a pipe that never runs dry, so without the cap the test fails on any machine. |
| A2 | Suppressed malformed messages | Messages after the first 10 per run were counted, but the count was logged only in `child_hung`. | Kept the 10-line cap, and added summaries: a `:hb` child's `child_exit` ends with `hb_valid`, `hb_malformed` and `hb_partial` for that run, and the periodic heartbeat line (every 10 s) carries `hb_malformed` for all runs. Tested in `test_hb_read_flood`. |
| A3 | Configuration vs runtime exit codes | `plant-capture`, `plant-hub` and `plant-supervisor` exit 2 only for usage or configuration errors found before running. `capture_run`'s `CAPTURE_EXIT_USAGE` (exit 2) comes only from its up-front config, env and sink checks. Runtime failures exit 1. Under the supervisor, the child's heartbeat fd is always a valid pipe, so the new exit 2 can only come from a hand-made command or a supervisor bug. | No change beyond fix 1. |
| A4 | Supervisor and systemd restarts | The supervisor exits 1 only for setup failures (run folder, `lock_busy`), fatal clock, `waitpid` or `pselect` errors, or a stop after log-write failures. `Restart=on-failure` with `RestartSec=10s` retries those indefinitely, and `RestartPreventExitStatus=2` stops only for usage errors. When every child has given up, the supervisor keeps running and logging its heartbeat; it does not exit, so there is no systemd restart loop. A second, hand-started supervisor on the same run folder would make the service log `lock_busy` every 10 s until it exits; the unit README says to run one instance only. | No change. Recorded. |
| A5 | Sensor-degraded behaviour | A capture whose sensor fails stays running, DEGRADED, with its own backoff capped at 8 periods, so there is no restart loop. The supervisor logs `child_state` only when the state changes. While the hub is down, the capture socket sink (#26) logs one `hub_drop` line per sample, bounded by the sampling rate, with counters on `hub_counts`. | No change. |
| A6 | Refused-storage retries | The agreed policy is kept: the hub exits 1, and the supervisor retries indefinitely with backoff up to 60 s. `child_degraded` is logged once. At the cap, each retry writes about 3 supervisor lines plus the hub's own refusal lines, about once a minute. | No change. See proposal P2. |
| A7 | Repeated pipe and log failures | `heartbeat_pipe_full` is logged for each skipped heartbeat, at most one per tick (10 s in production; 100 ms is the minimum tick), with the `skipped_full` count. It happens only while the supervisor is not reading. `heartbeat_pipe_failed` ends the run. The supervisor writes a log-write failure to stderr once and keeps a count. `heartbeat_read_failed` closes the pipe, so it is logged once per run. | No change. See proposal P1. |
| A8 | Shutdown races | A stop during a hang wins (`test_hb_stop_while_hung`). Stop signals are only taken in `pselect`, which A1 now guarantees is reached. | Covered by A1 and the existing tests. |

### Proposals, not done (policy or log retention, for Michael)
- **P1, a supervisor watchdog:** nothing restarts a supervisor that is alive but stuck. systemd `WatchdogSec=` with `sd_notify` from the supervisor loop would cover it. That is a new dependency or protocol, so it is a policy change.
- **P2, log retention:** the child logs and `supervisor.log` are append-only and never rotated (as #28 needs for the soak). After the soak, a rotation or size policy that keeps the raw soak evidence would bound disk use during long refused-storage or degraded periods. Not changed; the raw soak evidence must be preserved.
- **P3, rate-limit `heartbeat_pipe_full` and `hub_drop`:** for example, the first N lines, then one summary line per minute with counts. Optional; production rates are low.

### Round 3 fresh-context agent review (of the fixes above)
**Reviewer:** a new fresh-context subagent, under the same safety rules, working in its own copy taken before its findings were fixed.

**Verdict: no blockers.** In its copy, `make`, `make test`, `make asan` and `make memcheck` passed. Each new test failed when its fix was reverted:
- removing the read cap fails `test_hb_read_flood`;
- putting back `return 1` fails `test_capture_hb_exit_codes`.

Four parallel Valgrind runs of `test_hb_read_flood` passed.

| # | Finding | Handling |
|---|---|---|
| R3-S1 | If the read cap regressed, `test_hb_read_flood` would fail but leave its supervisor spinning at 100% CPU. The starved loop never acts on its parent-death SIGTERM. The reviewer found two such processes: one from its own run, which it killed, and one left by the author's mutation run (the author's cleanup matched a full path, but the process was started as `./build/...`). | **Fixed.** `flood_read` exits once the test process is gone. Re-running the mutation with the cap removed: the test fails at the same assertion and leaves no process. The author's leftover was killed. |
| R3-N1 | Stale comment: "read c's pipe until it is empty". | **Fixed.** |
| R3-N2 | The 1024-read drain assumed a 64 KiB pipe, but a child can enlarge its pipe, so the note "still being written" could be wrong. | **Fixed:** the comment and the note now say "data still left after the child ended". |
| R3-N3 | `char hb[96]` was one byte short of the theoretical maximum (truncated safely by `snprintf`). | **Fixed:** 128. |
| R3-N4 | The `now_ns < 0` → ERANGE branch cannot be reached, because `capture_read_clock_ns` already returns ERANGE for a negative time. | **Kept** as a defence. **Not covered by a test.** |
| R3-N5 | The emergency path (`emergency_group`) logs `child_exit` without the final drain, so its `hb_*` counts can miss bytes still in the pipe. | **Kept:** emergency path only, and the descriptor is still closed. Recorded here. |

The reviewer found no runtime path that now exits 2, no configuration path that still exits 1, and no weakened assertion. The old patterns were only made stricter.

**Mutation testing of these fixes** (desktop, scratch copy). **8/8 caught:**
- both read caps removed;
- the exit-status mapping forced to 1, both in the unit test and through the real `plant-capture` main;
- `mono_ns` dropped;
- a time invented on a clock failure;
- `mono_errno` dropped;
- the `child_exit` summary zeroed.

### Results after round 3 (desktop, x86-64, SIMULATED; no Pi, no sensors)
- `make clean`, then `make`, `make test`, `nohup make test`, `make asan` and `make memcheck`: all exited 0.
  - 28 test programs passed, plainly and under `nohup`.
  - No sanitizer reports.
  - 103 of 103 Valgrind summaries were clean.
  - One known skip: `test_start_retry` under Valgrind (ETXTBSY; Valgrind cannot continue after a failed `execve`).
- `test_supervisor_linux` repeats: 5/5 normal, 3/3 ASan.
- **Pi validation is Michael's:** the real `plant-capture` binary with sensors, the hub under the supervisor, and the service. Nothing here was run on the Pi.

## Integration testing and the start-order fix (desktop, SIMULATED)

**Trees tested:**
- merged `main` `9b3065c`;
- `main` + #33 `54f0a1d`: the merge tree equals #33's tree, so no local merge was needed.

Michael's hub heartbeat sender had no branch yet. The captures were `test-capture-sim` (fake, always-failing I2C), exposed as `plant-capture` by a scratch symlink. The evidence is kept privately, outside the repository.

**Results:**
- **`main`:** `make`, `make test` (26), `make asan` and `make memcheck` (87/87 clean) all exited 0.
  - **Scenario:**
    - 3 hub SIGKILLs: each restarted and recovered, with continuous numbering.
    - A damaged log (2000 bytes appended): refused with exit 1 and retried at 4, 8, 16 and 32 s, with the file unchanged. After the file was restored, the hub recovered.
    - Ordered stop exit 0, and `storage-dump` PASS.
  - **Not on `main`:** degraded logging, heartbeats and hang detection (all in #33).
  - The first scenario run on `main` was invalid because of a bug in the author's script. It was kept and labelled.
- **`main` + #33:**
  - **Faults:**
    - Captures sent their first heartbeats, then went DEGRADED without restarts.
    - A light SIGKILL: crashed, then restarted.
    - A soil SIGSTOP: `child_hung` 29.9 s later, SIGKILL 15.0 s after that, then restarted.
    - 3 hub crashes, each recovered; `child_degraded` was logged for the hub; the refused log behaved as on `main`.
    - Ordered stop: captures before the hub.
  - **Storage:**
    - No readings were stored in that faulted run. The first hub was SIGKILLed at about 56 s, before its 59 s batch flush, which is the documented SIGKILL loss. The report flagged it.
    - A fault-free 75 s run stored 23 records (11 light, 11 soil). The soak report's cross-check matched.

**Integration problem: start order.**
- The supervisor starts children in the order given, and the unit listed the captures first.
- Each capture's first reading came 1–3 ms before the hub listened, so it was dropped (`hub_drop reason=connect_failed`) on every start.

**Fix, limited to the order:** the unit and the README now list `hub:last:once` first. No buffering was added, and the no-queue design is unchanged.

**Measured on the desktop, 10 short runs each:**
- hub first: 10/10 started hub, light, soil, with **0** dropped first readings;
- captures first: 10/10 dropped both first readings;
- all 20 runs stopped both captures before the hub (`:last`) and exited 0.

**Not guaranteed:** starting first does not make the hub ready first. On a Pi, or with a large log to recover, a first reading can still be dropped and logged.

`test_hub_listed_first` checks the start order and the `:last` stop order.

**Checks after the start-order change:**
- `systemd-analyze verify` is clean, both on the template and on a copy with the paths filled in.
- `make`, `make test` (28 programs, including `test_hub_listed_first`), `make asan` and `make memcheck` (104 of 104 Valgrind summaries clean) all exited 0.
- The supervisor process test passed 3/3 repeats.
- Same single skip: `test_start_retry` under Valgrind.
