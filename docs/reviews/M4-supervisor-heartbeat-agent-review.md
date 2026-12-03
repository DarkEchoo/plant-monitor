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
