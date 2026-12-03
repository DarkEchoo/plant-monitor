# M4 supervisor core: fresh-context agent reviews

**Change reviewed:** the first version of `plant-supervisor`.
- New files: `include/supervisor/supervisor.h`, `include/supervisor/supervisor_linux.h`, `src/supervisor/supervisor.c`, `src/supervisor/supervisor_linux.c`, `src/supervisor/supervisor_linux_sys.h`, `src/supervisor_main.c`, `tests/test_supervisor.c`, `tests/test_supervisor_linux.c` and `tests/fake_child.c`.
- Also changed: the `Makefile`.
- The work started from `main` at `0082caa`. The proposed commit is on `main` at `3fb5df4`, after #21, #23, #24 and #26 merged.
- The only conflict was in the `Makefile`, where both sides had only added lines. The resolution keeps every line of `main`: four of them only gain a line continuation, and the supervisor's lines come after `main`'s. This was checked line by line.

**Reviewers:** fresh-context Claude Code subagents with no session history.
- Each received the requirements, the file list, the safety rules for this desktop and read-only instructions.
- Each built and ran its experiments only in its own temporary copy.
- **Round 1:** a first reviewer was stopped by accident before it reported, and could not be resumed. A replacement reviewed the unchanged tree (content hash `fdbb7035…`).
- **Round 2:** a new reviewer checked the code after the round 1 fixes (hash `2ae552ac…`), as Jesse asked:
  - whether the two blockers are resolved;
  - whether the ASan-only child cleanup in the tests is safe;
  - whether the evidence for its cause holds.

**Dates:** 2026-12-02 and 2026-12-03. **Machine:** Jesse's Ubuntu desktop (x86-64, Linux 7.0.0-44-generic, GCC 15.2.0), **not the Pi**.

These agent reviews do not replace Michael's review.

## Scope of this version

- **Detected:** a child that exits or is killed by a signal (`waitpid`).
- **Not detected:** a child that stays alive but is stuck. That needs the heartbeat pipe ("Heartbeat messages" in `docs/design.md`), which is not built and still needs Michael's agreement.
- **Hub restarts:** the hub is not restarted. Until storage recovery (Michael's #27, a draft awaiting Jesse's review) is merged and its integration is reviewed, `plant-hub` must run as `hub:last:once`. `--help` shows that example.
- **No real hub or sensor is used.** The tests use only `test-fake-child`.

## Verdicts

- **Round 1:** two blockers, three should-fix items and seven nits. All are fixed except N5, which is left for Michael.
- **Round 2:** **no blockers remain.** B1 and B2 are confirmed resolved by experiment. One new should-fix and some nits, handled below.
- **After round 2,** the author's final checks found two more test problems, P1 and P2. Both are test-only and fixed below.

## Round 1 findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| B1 | After `fork`, the child still had the supervisor's SIGTERM/SIGINT/SIGCHLD handlers, which only set a flag. Suppose the supervisor dies after the child's `getppid` check but before `execv`. The parent-death SIGTERM stays pending, then is caught by that handler when the mask is restored, and the program starts orphaned. The reviewer showed this by running it. | **Fixed.** Before the mask is restored, the child sets SIGTERM, SIGINT, SIGCHLD and SIGPIPE to the default, and SIGHUP back to what the supervisor inherited. **New test:** `test_parent_death_after_check`. Through the seam, the supervisor is killed right after the check, and the test expects the child to die by SIGTERM with no "start" event. |
| B2 | ENOENT, EACCES or ENOEXEC on *any* start attempt was treated as permanent, so a program that had already run was given up forever if one restart hit a missing or half-written binary, as happens during a rebuild. The reviewer showed this by running it. | **Fixed.** These errnos are permanent only before the program has ever been exec'd (`supervisor_start_error_is_permanent(err, ever_started)`). After that they are retried, logged with `likely_config=1 ran_before=1`. **New tests:** a policy test, and `test_restart_after_program_missing`, which renames the program away during the backoff and then puts it back. |
| S1 | A second stop signal during the final cleanup killed the supervisor (exit 143, no `supervisor_exit` line), because `restore_signals` put back SIG_DFL before unblocking. | **Fixed.** The mask is restored first, while `on_stop` is still installed, and the exit line is written before the signals are restored. **Checked by injection** in a scratch copy (`raise(SIGTERM)` just before the final marker write): it now exits 0 and writes the exit line; before the fix it exited 143. There is no automated test, because the window is only reachable by injection. |
| S2 | The rule "never restart the real hub against existing storage" was not stated or enforced. | **Fixed.** A new `NAME:once` suffix starts a child but never restarts it automatically. The help text (with the example `-- hub:last:once /path/to/plant-hub ...`) and the headers say `plant-hub` must use it until storage recovery exists. **New test:** `test_once`. |
| S3a | No test caught `next_wake` ignoring the stop deadline, so SIGKILL could wait for the next heartbeat. | **Fixed (test).** `test_wakeups_on_time` uses a 5 s heartbeat and checks an upper bound: SIGKILL within the stop limit plus 1 s. |
| S3b | No test caught `next_wake` ignoring a restart time. | **Fixed (test).** The same test checks that each restart comes within its delay plus 1 s. |
| S3c | No test reached any fatal path. | **Fixed.** `supervisor_sys` now has a `pselect` seam. `test_fatal_error` makes the wait fail and checks four things: the log shows `pselect_failed` and `emergency_stop`; the supervisor itself stopped and reaped both children, in order; the marker is still `state=running`; and the exit status is 1. The first version of this test passed even with the emergency stop removed, because the parent-death signal ended the children instead. It now checks the supervisor's own `child_term` and `child_exit` lines, and per pid that neither child was left for the test to reap. |
| N1 | `waitpid(-1, …, 0)` in the race test could hang instead of failing. | **Fixed:** a timed `wait_any` replaces it. |
| N2 | The child closed up to 65,536 descriptors one by one, and any above that cap were not closed. | **Fixed:** on Linux 5.11 and later, one `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)` call. The loop stays as the fallback. |
| N3 | The header said signals are set up before the first log line; the code did the reverse. | **Fixed:** signals are now set up first. |
| N4 | SIGHUP killed the supervisor without an ordered stop. | **Fixed:** SIGHUP, meaning **terminal hangup** (the controlling terminal or SSH session went away), is a stop request, unless it was already ignored, as under `nohup`. It is documented separately from **Ctrl-C (SIGINT)**, which the terminal sends to the whole foreground group; because the children are in their own groups, only the supervisor acts on it. **New test:** `test_sighup` covers both cases. |
| N5 | `docs/design.md` "Architecture" says the supervisor checks heartbeats, and the failure-mode table lists "missed heartbeat"; this version does neither. | **Not changed here.** Michael's open #27, and the draft PRs stacked on it, also edit `docs/design.md`. The code, headers, `--help` and each heartbeat line (`hang_detection=none`) state the limitation, and the PR asks Michael how he wants the design worded. |
| N6 | The help text said a stop exits 0, but it exits 1 if any log line failed. | **Fixed:** the wording is now "0 after a clean stop with every log line written". |
| N7 | One assertion in `test_failure_bounded` could not fail. | **Removed.** |

### Found by the author while fixing round 1

| # | Finding | Handling |
|---|---|---|
| A1 | On the emergency-stop path, `child_exit` lines always had `runtime_ns=0`. | **Fixed:** computed from the clock (0 only if the clock itself fails). `test_fatal_error` checks it. |
| A2 | Under `make asan` only, `test_fatal_error` and the race tests sometimes reaped a process the test had not started. | **Test-only; the supervisor is not at fault.** See "LeakSanitizer tracer strays" below. |

## Round 2 findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| B1, B2 | Are the round 1 blockers resolved on the final code? | **Resolved, confirmed by experiment.** Reverting B1 fails `test_parent_death_after_check` at the `orphan > 0` assertion: the orphan exec'd and ran. That happens in both the normal and ASan builds. Reverting B2 fails `test_supervisor.c` (`!supervisor_start_error_is_permanent(ENOENT, 1)`) and `test_restart_after_program_missing`: the log showed `permanent=1` and then `child_gave_up`. |
| R1 (should-fix) | When stdout and stderr both went to a closed pipe, the final stderr report ran after `restore_signals` had put SIGPIPE back to the default. The supervisor was then killed by SIGPIPE (status 141) instead of exiting 1. The reviewer reproduced it and confirmed the order with strace. The children had still been stopped cleanly. | **Fixed:** the report is written before the signals are restored. **New test:** `test_closed_output_pipe`. Every log write fails with EPIPE, the child is still stopped, and the exit status is 1. |
| R2 (edge case) | A supervisor started with SIGTERM blocked passed that mask on to its children. A pending parent-death SIGTERM could then survive into `execv`, and a stop SIGTERM would only end the child at the SIGKILL timeout. | **Fixed:** children get the original mask, but always with SIGTERM unblocked. **New test:** `test_term_blocked_at_start` checks that the child has SIGTERM unblocked and that it is stopped without SIGKILL. |
| R3 (nit) | `wait_any` could return a stray that exited between the cleanup and `waitpid(-1)`. That causes a false failure, never a hidden one. | **Fixed:** it looks at a child with `waitid(WNOWAIT)` and reaps exactly that pid. |
| R4 (nit) | When an assertion fails, the forked test supervisor kept running unsupervised and holding the caller's stdout. | **Fixed:** in the tests it gets a parent-death SIGTERM, checked with `getppid`, so it stops its children and exits. |
| R5 (nit) | `--help` had no literal `hub:last:once` example. | **Fixed:** it now shows `-- hub:last:once /path/to/plant-hub ...`, and the help test checks for it. |
| R6, R7 (nits) | Registry pid reuse, and a short registry write. | **Accepted and documented** (see "Known limits" below). Both cause false failures, or need a contrived tmpfs short write. |

## Found by the author after round 2 (both test-only)

| # | Finding | Handling |
|---|---|---|
| P1 | In 1 of 10 ASan runs (leak check on), `test_parent_death_race` reaped a child that had not exited normally. | **Cause, observed directly:** an instrumented ASan run (1 failure in 30) showed the reaped child was an **unregistered** `test-fake-child` **killed by signal 9**. In the same run, the stray cleanup had declined it, because the cleanup accepted only exit status 0. This is the same LeakSanitizer tracer, ending by its own parent-death SIGKILL instead of finishing. **Fixed:** the cleanup also takes an unregistered `test-fake-child` killed by SIGKILL. Registered children, and any other signal or exit status, are still never taken. `test_stray_filter` gained a registered SIGKILLed child (always left) and an unregistered SIGKILLed child (taken in ASan builds, left otherwise). |
| P2 | After the desktop was rebooted, `test_crash_restart` failed in every run (30 of 30 in ASan; the normal build is affected the same way): the failure count was reset between crashes. | **Cause, measured:** core dumps now go to a pipe handler (`core_pattern = \|/usr/share/apport/apport …`). The kernel runs a pipe handler even with `RLIMIT_CORE` 0, and the crashing process is not reaped until the handler finishes. The fake child's `abort` took about 1.07 s in both builds, longer than the tests' 1 s reset window, so each crash looked like a long healthy run. **Fixed in the test helpers:** on Linux, the deliberately crashing children (the fake child's `abort` mode, and the classify children in `test_supervisor.c`) also call `prctl(PR_SET_DUMPABLE, 0)`, so the kernel skips the core dump and its handler. The abort now takes 3–5 ms. No crash reports were written either way. **Product note:** on a system with a pipe core handler, a crashed child's measured run time includes the dump time. That only matters for the 300 s reset rule, so it is noted, not changed. |

## LeakSanitizer tracer strays (A2 and P1, test-only)

**Cause.** When a program built with ASan exits, LeakSanitizer clones a tracer process that ptrace-attaches to it to run the leak check. If the supervisor's stop SIGTERM ends a fake child during that check, the tracer is orphaned. Because the test is a child subreaper, the tracer becomes the test's child. It then either finishes and exits 0, or is killed by the SIGKILL parent-death signal LeakSanitizer sets on it.

**Evidence, from the most direct down:**
- **Standalone harness** (a scratch file; not committed, and later lost when the scratch folder was cleared). It acts as a subreaper and starts the ASan fake child in `exit 1` mode. It catches the fake child's own child while that child is alive, then sends the fake child SIGTERM. In 3 of 3 attempts, run by the author and again by the round 2 reviewer:
  - the child was named `test-fake-child`;
  - it was the fake child's `TracerPid`;
  - after the SIGTERM it was reparented to the harness and exited 0.

  With `ASAN_OPTIONS=leak_check_at_exit=0` it appeared in 0 of 200 attempts.
- **The SIGKILL ending (P1):** seen directly in an instrumented run of this suite, as above.
- **The fake child's own runtime is the source** (round 2 reviewer):
  - ASan test binary with a non-ASan fake child: 0 strays in 5 of 5 runs;
  - both built with ASan: 0 to 2 strays per run in 5 runs.
- **It is the exit-time check specifically:** with `leak_check_at_exit=0`, which is narrower than `detect_leaks=0`, there were 0 strays in 5 of 5 runs (reviewer).
- **Consistent with the code:** only fake children that leave through `exit()` run the exit-time check (`exit N` and `counter` modes). `run` mode leaves through `_exit`.

**Handling, in the tests only:**
- Tests that expect a specific child wait for that pid (`reap_orphan`, and the per-pid ECHILD checks in `test_fatal_error`). `wait_any` reaps exactly the child it looked at.
- **In ASan builds only,** `reap_lsan_strays` reaps a child only if all of the following are true:
  - it has **exited with status 0 or been killed by SIGKILL**;
  - it is named `test-fake-child`;
  - its pid is **not** in a fake-child registry. Every fake child writes its pid there first thing in `main`; a tracer is cloned at exit and never does.
- If the registry can't be read, nothing is reaped. The count is printed.
- **What it leaves for the strict checks:**
  - a fake child that ran and was leaked by the supervisor;
  - a child that crashed, was killed by any other signal, or exited nonzero;
  - a pre-exec child, which still has the test's name.
- **Normal and Valgrind builds** keep the strict "no child left" check.
- **Self-test** `test_stray_filter`, in every build, covers five cases: registered children (one exited 0, one SIGKILLed) and a child that never exec'd are always left; unregistered `test-fake-child`s (one exited 0, one SIGKILLed) are taken in ASan builds and left otherwise.
- **ASan mutants, run with leak detection on:** B1 reverted; the parent-death signal disabled; the emergency stop disabled; and the emergency stop disabled with every log-line check in that test removed, leaving only the per-pid leak checks. All four fail, including after the P1 change (see the mutation run below).

**Known limits, accepted:**
- **Pid reuse:** a tracer that reuses an earlier fake child's pid is not reaped, and the suite fails.
- **Short registry write:** a short `O_APPEND` write to the registry, which would need a short write on tmpfs, could make a later pid look unregistered. That fake child would itself exit 89.
- **SIGKILL before registration:** a supervisor child SIGKILLed before the fake child's `main` registers it, and then left unreaped by the supervisor, would be taken in ASan builds. Normal and Valgrind builds would still catch it.

## What the reviewers verified as correct

- **Exit-status contract:** it matches `plant-capture` on `main`. Status 2 comes only from usage or configuration errors. `plant-hub` on `main` 3fb5df4 has the same 0/1/2 shape in `src/hub_main.c`.
- **Signals:**
  - SIGCHLD and the three stop requests are blocked outside `pselect`, so no wakeup is lost.
  - The stop is noted before reaping.
  - The `waitpid` loop handles EINTR and ECHILD.
- **Stop order:** the `:last` group gets SIGTERM only after the first group is reaped, there is no busy loop after SIGKILL, and deadlines are measured after the work is done.
- **Backoff arithmetic:** saturating, never 0, capped.
- **After `fork`:** only async-signal-safe calls are made, the report pipe is close-on-exec, and a failed start is reaped at once.
- **Descriptors:** every one is close-on-exec and closed on every path.
- **Lock and marker:** the lock is taken before the marker is read or written. The marker is written with fsync, rename, and fsync of the folder, and its parsing is bounded.
- **Logging:** a heartbeat line at startup, and a LIVE/SIMULATED label and `mono_ns` (or `mono_ns=none`) on every line.
- **Build:** no VLAs, and it builds with `-Wall -Wextra -Werror -pedantic`.
- **Round 2 re-checks:**
  - S1: the order is correct.
  - S2: `:once` is parsed in either order, together with `:last`.
  - S3: the seams and tests are present and pass.
  - N1–N4 and N6: fixed.
  - `runtime_ns`: computed from the clock.
  - SIGHUP: described as terminal hangup, separately from Ctrl-C.

## Author's checks on the proposed commit

All checks ran on the desktop on 2026-12-03, on the proposed commit content: `main` 3fb5df4 plus this change, with code hash `6476402…`, which did not change during the checks. Every build started from `make clean`.

| Check | Result |
|---|---|
| `make` | exit 0, no warnings |
| `make test` | exit 0; 20 test programs passed, including the hub, wire and capture-socket tests already on `main` |
| `make asan` | exit 0; 20 programs passed; no AddressSanitizer, LeakSanitizer or UBSan report. The only matching log line is the test's own count, "reaped 2 LeakSanitizer tracer stray(s)" |
| `make memcheck` | exit 0; 76 Valgrind summaries, all "0 errors". One skip: `test_start_retry` (ETXTBSY), because Valgrind cannot continue after a failed `execve` |
| `test_supervisor_linux`, repeated | 20 of 20 passed (normal build) |
| `test_supervisor_linux` under ASan, repeated with leak detection on | 30 of 30 passed after the P1 fix (0 to 3 strays reaped per run); `test_supervisor` under ASan also passed |
| Leftovers | no test processes, no new `/var/crash` files. Temporary folders left by earlier failing diagnostic runs and mutants were removed, and only those confirmed as this work's |

**Mutation run**, against the final code: each mutant was built in a scratch copy, and both supervisor test programs were run under a timeout.

- **Caught (17 of 18):**
  - B1 and B2 (normal build);
  - signal mask not restored in the child;
  - S2 `:once` ignored;
  - S3a and S3b wake-up deadlines;
  - S3c emergency stop disabled;
  - SIGHUP not a stop request;
  - `nohup` ignore overridden;
  - R1 stderr report after SIGPIPE is restored;
  - R2 child inherits a blocked SIGTERM;
  - no descriptors closed (neither `close_range` nor the loop);
  - children share the supervisor's process group (both sides);
  - **under ASan with leak detection on:** B1 reverted, the parent-death signal never set, the emergency stop disabled, and the emergency stop disabled with only the per-pid leak checks left. These four show the ASan-only cleanup (including its SIGKILL rule) does not hide leaked supervisor children.
- **Survived (1): S1**, restoring the mask before the handlers. With the mask restore removed, the suite still passes: no automated test reaches the window, and `plant-supervisor` exits right after `supervisor_run`. **S1 is verified only by the manual injection described above,** and is not counted as an automated catch.
- **Control:** the fallback descriptor loop with `close_range` skipped passed, as it should.

An earlier full run of 36 mutants (2026-12-02, on the code before R1–R5 and P1–P2) caught 32. Its two group survivors only removed `setpgid` on one side, which the other side still covers; removing it on both sides is caught. Its third survivor was the same kind of control. One mutant there did not apply cleanly; it is the "signal mask not restored in the child" mutant above.

No `/dev/i2c-*` device was opened, and no sensor, `plant-capture`, `plant-hub` or storage log was used by the supervisor tests. (`make test` also runs the existing capture and hub tests on `main`, which use mocks and temporary folders.) Nothing here is a live, Pi or soak result.
