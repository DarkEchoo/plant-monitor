# Jesse's prompt log

Add 6-10 annotated episodes by M5. Include at least one revised plan, one real-
hardware failure, one review of your partner's work, and one agent-introduced
bug that you caught.

## Episode: review of Michael's PR #5 (design and storage plan), 2026-10-24

- **PR:** https://github.com/DarkEchoo/plant-monitor/pull/5, "Michael/storage design", head `8b51388`, documentation only (`docs/design.md`).
- **My decision:** request changes on the design.
  - Define validity by the driver's overall success, not by the I2C status alone.
  - Preserve the driver's failure stage and, when present, the rejected value. The proposed byte layout is optional.
  - Keep heartbeats running during retry backoff.
  - Specify that timestamps are taken at capture time, and define exactly what they mean.
  - Define when the clock is trusted while offline, and keep storage bounded then. Skipping age-based deletion must not allow unlimited disk growth.
- **Optional nits:** CRC variant, magic value, millilux wording.
- **Deferred:** when to re-run sensor initialization will be agreed during the capture-process design.

## Episode: agent-introduced test gap in sensor-diag clock order, 2026-10-24

- **Change:** sensor-diag (PR #8, commit `201064f`). Claude wrote the code and the tests.
- **Intended behaviour:** read both clocks immediately *after* each measurement attempt, including failed ones, so the timestamps mark when the attempt completed.
- **Gap:** the code did read the clocks after each attempt, but no test checked the order. The fresh-context reviewer agent found this: in a scratch copy it moved both clock reads before the measurement, and the whole suite still passed. Claude then reproduced the result.
- **Fix:** sequence assertions. The fake clock records how many mock script steps had run at each clock read, and the tests check that the measurement's steps ran first, for successful, failed and rejected attempts.
- **Evidence:**
  - With the clocks moved before the measurement, the suite then failed (`test_all_ok_exact_output`).
  - The real code passed the recorded checks: `make clean`, `make`, `make test`, `make asan`, `make memcheck` and `make test` all exited 0.
- **My role:** I reviewed the reviewer's report and asked for this entry. I did not find the gap myself.

## Episode: timestamped capture heartbeat and exit lines (M4 prep), 2026-12-01

- **Change:** branch `jesse/capture-log-times` from `origin/main` (`cacbf9e`). This is the M3 item from my PR #21 review: `capture_log_heartbeat` and `capture_log_exit` now take a `CLOCK_MONOTONIC` time and a clock errno from the caller.
- **Plan first:** Claude read the code and PR #21, then proposed a plan. I approved it before any edit.
- **My decisions:**
  - Use `CLOCK_MONOTONIC` only, as design line 108 in PR #21 asks. The wall clock is normally untrusted offline.
  - Follow the sample-line convention:
    - a successful read prints `mono_ns=<ns>`;
    - a failed read prints `mono_ns=none`, with `mono_errno=<N>` at the end of the line;
    - a time is never printed after a failed read.
  - If the read for the log line fails and nothing is buffered, the failure is logged and capture continues. If records are buffered, a failed flush clock read stays fatal (`flush_clock`, `SINK_FAILED`), as before.
  - `capture_run` is unchanged. `capture_read_clock_ns` exposes its existing clock check so `capture_main.c` can read the exit time. A failed read never changes the exit code.
- **Revised after the fresh-context review:** Claude's first version read the clock once before writing the heartbeat line and reused that time for the flush. The reviewer pointed out that a slow write would make the flush check use a stale time, so the flush could come one heartbeat late. The plan had wrongly said this behaviour was "preserved". Now:
  - the clock is read again after the line when records are buffered, as it was before;
  - a test counts clock reads (1 when nothing is buffered, 2 when records are buffered);
  - when that test was run against the one-read version, it failed.
- **Clarified after the review, at my request:**
  - `mono_ns` is the time read just *before* the line is written. It does not prove when the write finished: a blocked stdout makes the line appear later. `capture_log.h` now says so.
  - The two heartbeat clock reads are independent. The read for the log line can only change what the line prints, never the result. The flush read, made only when records are buffered, decides whether the heartbeat is fatal.
  - Before this, tests covered only both reads succeeding or both failing. A fixture option that fails only one chosen read now covers the two mixed cases:
    - the line's read fails and the flush read succeeds: not fatal, the line prints `mono_ns=none`;
    - the line's read succeeds and the flush read fails: fatal `flush_clock`, the line prints its time.
  - Run against a version where a failed line read also makes the flush fatal, the mixed-case test failed.
- **Left for Michael:** `capture_store.c` reports a bad clock value as EOVERFLOW, but `capture_read_clock_ns` reports EINVAL or ERANGE. I documented the difference instead of changing his errno. The `store_*` lines still have no time; that's follow-up work.
- **Tests:** every new test was run against deliberately broken code, and each broken version failed:
  - the clock failure always fatal;
  - the clock failure never fatal;
  - a time printed after a failed read;
  - `mono_errno` missing;
  - the stale flush read;
  - a failed line read that also makes the flush fatal.
- **Evidence:** on my Ubuntu desktop (x86-64, not the Pi), from `make clean`:
  - `make`, `make test`, `make asan` and `make memcheck` exited 0;
  - 13 test programs passed normally and under ASan/UBSan with no sanitizer reports;
  - Valgrind reported 0 errors and all heap blocks freed for all 13.
- **Limits:**
  - All of this is SIMULATED/mock and OS-only evidence. No hardware, sensor validation, Pi run or soak.
  - `capture_main.c` is checked only by compiling it and by review.
  - The `INT64_MAX` clock test is skipped where `time_t` is 32-bit.
- **Approval:** Michael has not yet agreed to the edits in his `capture_store.c` (from my PR #21 review). The draft PR asks him to.
- **Transcript:**
  - `transcripts/Jesse/M4/10052d42-7402-47f2-821c-6da86ebf0c25.jsonl` is a **CHECKPOINT**. This session was still running when it was copied, so the file ends before the commit, the push and the PR.
  - **Not committed yet, by my decision.** The checkpoint contains my personal email address in Claude Code's session metadata, and this repository is public. It stays local and untracked, as an unedited copy, until I decide how to submit it. My unpushed review-branch transcript (`91feebbe…`, commit `94cc120`) has the same issue.
  - `transcripts/Jesse/M4/agent-a9952362aa4826a30.jsonl` is the fresh-context reviewer's transcript. That agent had finished, so the copy is complete.

## Episode: review of Michael's M4 stack (#21, #23, #24), 2026-12-02

- **PRs, reviewed in dependency order, each at its own head and against its own base:**
  - #21, hub and IPC design, `97bb00b`: https://github.com/DarkEchoo/plant-monitor/pull/21
  - #23, shared wire v1 module, `f7ed847`, based on #21: https://github.com/DarkEchoo/plant-monitor/pull/23
  - #24, the hub, `97f38e5`, based on #23: https://github.com/DarkEchoo/plant-monitor/pull/24
- **My decision: approve all three.** I authorized Claude to submit the APPROVE reviews if its review supported them. Before each one it rechecked the head SHA, and each review is pinned to the commit it reviewed. Claude merged and retargeted nothing.
- **#21:** my blockers B1–B3 (processing stages and loss classes, buffering and shutdown, the wire v1 contract) are resolved in `324e0d7`. Ownership is now marked agreed. Wire v1 reserves 0 as "missing", with the `stored_time` change. Non-blocking follow-ups for Michael:
  - the hub should log the peer PID (`SO_PEERCRED`), which I asked for in M1;
  - the soil recovery time (up to about 8 minutes) and the 15 s grace period should be described as provisional;
  - the retry rule should list the exact errnos;
  - one heading is empty, and some status text is out of date.
- **#23:** the code matches the contract. Claude traced `storage_record_from_sample` against every rule and confirmed that any record the producer can build passes `wire_check`, so the sink can reuse the encoder as is. I approved the code, but the merge must wait for Michael's fresh-context review, which hadn't been run yet.
- **#24:** no blockers. Should-fix: the hub doesn't log the peer PID. Nits: a test fails with an unclear message when `TMPDIR` is long, and the hub doesn't check that the data folder is private. The review report isn't committed under `docs/reviews/`, and the PR checklist is out of date.
- **Agent mistake that Claude caught itself:** the first #24 test run failed because Claude had set `TMPDIR` to a long scratch path. The hub socket path came to 152 bytes, and the hub correctly refused it (`socket_path_too_long`). Claude found the cause in the hub's own log line before reporting anything. It reran with the default environment, the run passed, and it reported a test-message nit, not a hub bug.
- **Evidence, all on my desktop (x86-64, not the Pi), in isolated worktrees:**
  - #23: `make`, `make test`, `make asan` and `make memcheck` exited 0. All 14 test programs passed, and Valgrind was clean for 14 of 14.
  - #24 alone, and #24 merged with `main` (adding #22): the same four checks exited 0. All 16 programs passed, and 34 of 34 Valgrind summaries were clean. `test_hub_linux` passed 10 of 10 repeats.
  - Michael's Pi results are his own evidence, and we did not repeat them.
- **Missing process records, as reported:**
  - #23 has no fresh-context review yet;
  - #24's review report isn't committed;
  - #21's design changes after my review had no second agent review.

## Episode: capture socket sink and `--hub-socket` (M4 step 3), 2026-12-02

- **PR:** https://github.com/DarkEchoo/plant-monitor/pull/26 (draft). Branch `jesse/capture-socket`, based on `michael/wire-v1` (#23), because #23 isn't merged yet. Commits:
  - `13723ed`: merges `main` (for #22) and nothing else;
  - `8a608fa`: the sink;
  - `fb60877`: the review record.

  The PR is to be retargeted to `main` after #23 merges.
- **Plan first:** I approved Claude's plan and branch strategy, with these clarifications:
  - each reading gets one connect attempt if disconnected, plus at most one reconnect-and-resend, with no loops;
  - every non-blocking connect result is handled explicitly, and an incomplete connection is closed, not kept;
  - a small production `SO_SNDBUF`, with the requested and actual sizes logged;
  - a test that sampled equals socket-accepted plus dropped, including when the text log fails.

  Claude worked in a separate worktree and showed me the diff before any commit.
- **Implementation decisions:**
  - Encoding goes only through Michael's `wire_encode_sample`; the wire and storage formats are unchanged.
  - The message is sent before the sample's text line (agreed M2).
  - A resend happens only after `send()` returns −1 with `EPIPE`/`ECONNRESET`/`ENOTCONN`, and only once.
  - `EAGAIN` or `EINTR` drops the reading and keeps the connection. A partial send closes it, and that reading is never sent again.
  - Guarantee: the sender never resends a reading after any of its bytes were queued, so the sender itself adds no duplicates. **This is not an end-to-end exactly-once claim.**
  - A text-log failure is fatal. A send failure never is.
  - The production `SO_SNDBUF` request is 4096 bytes. **Observed on my desktop only:** the kernel reported 8192 and accepted 11 sends of 48 bytes, against 278 with the default. That's an observation, not a bound on lost readings.
  - `capture_run` is unchanged. A new `capture_parse_args_output` takes exactly one of `--hub-socket` or `--store-dir`, and the existing parsers are unchanged.
- **Agent mistakes caught during development:**
  - **Descriptor baseline:** the test harness took its descriptor count after opening the test log, so the end-of-test check failed falsely. Fixed: a baseline at the start of each test, plus a second baseline taken once the log is open.
  - **Mock script one reading short:** the capture_run test script had one reading too few for 8 heartbeats, and the mock device's close reported `CLOSE_FAILED`. Fixed to 8 readings, 8 heartbeats.
  - **Exit status:** `rc |= …` in `capture_main.c` could turn a usage exit (2) into 3. Claude caught it in self-review before any test ran, and changed it back to `rc = 1`.
  - **Mutation runner:** it counted a build failure as a caught mutation. Claude rechecked: one mutant didn't compile, so it rewrote that mutant to compile and confirmed that a test assertion catches it.
- **Fresh-context review** (`docs/reviews/M4-capture-socket-agent-review.md`): no blockers.
  - S1: `docs/design.md` says capture keeps the default `SO_SNDBUF`. Left for Michael, because that text is in #21; the PR asks him to decide.
  - S2: no test checked the socket's non-blocking and close-on-exec flags. Fixed with assertions on the real socket.
  - S3: on macOS, SIGPIPE could kill the test. Added `SO_NOSIGPIPE`, used only when `MSG_NOSIGNAL` is missing. **On Linux that branch is not compiled, so it has not been compiled or tested on my desktop, and nobody has built it on macOS yet.**
  - S4: the send-before-log test couldn't detect the wrong order. Added `test_send_order`, which checks inside `send()` that the sample line hasn't been written yet.
  - Every fix was re-checked against a broken version, which failed.
- **Wording corrected at my request before the PR:**
  - "no duplicates" was narrowed to the sender-side guarantee above;
  - socket capacity is described as a desktop observation;
  - in this follow-up, the SIGPIPE branch is described as not compiled or tested on Linux.
- **Tests:** 16 tests in `test_capture_socket` and a new `test_output` in `test_capture_args`.
  - The socket tests use the unchanged `capture_run` with a scripted BH1750 mock, real temporary Unix sockets checked with the hub's `wire_stream`, and a scripted syscall table for injected failures.
  - Both new test files failed to build before their code existed.
  - 17 deliberately broken versions of the sink each compiled, and each failed a test assertion.
- **Evidence, on my desktop (x86-64, Linux 7.0, GCC 15.2.0, Valgrind 3.26.0), on the exact committed content:**
  - `make`, `make test`, `make asan` and `make memcheck` all exited 0, with no warnings;
  - 15 test programs passed, with no ASan/UBSan reports, and Valgrind was clean for 15 of 15;
  - the socket tests passed 20 of 20 repeats;
  - manual `plant-capture` runs used only usage errors and an absent bus (`--bus 4294967295`, checked with `stat` first).
- **Limits:** desktop and SIMULATED evidence only. No Pi run, no live sensor, no run with Michael's real hub, and no soak. The macOS SIGPIPE branch is unverified.
- **Not started:** the supervisor and the heartbeat pipe.
- **Transcript:** this session's raw transcript and the reviewer agent's transcript are kept unedited, with SHA-256 checksums, in a private folder outside the repository. **They are not committed**, because the session metadata contains my personal email and this repository is public. The copies are checkpoints taken while the session was still running.

## Episode: supervisor core, crash recovery and two review rounds (M4), 2026-12-02 to 2026-12-03

- **Request and plan:** I changed the priority to automatic crash recovery and recovery logging. Claude first inspected the repository, Michael's hub and storage code, the open PRs and the design, and proposed a plan with ownership boundaries. I approved the supervisor-core scope only:
  - its own worktree, branch `jesse/supervisor-core`;
  - provisional defaults: backoff 1 s doubling to 60 s, reset after 300 s healthy, retry indefinitely except documented configuration errors;
  - a `supervisor.state` marker and the Linux parent-death signal.
- **Conditions I set:**
  - verify that exit 2 really means a configuration error in every supervised program before treating it as permanent;
  - never permanently abandon a recoverable failure;
  - make the marker safe against concurrent instances, and say it detects an unclean previous run, not why the run stopped;
  - test the parent-death race;
  - keep exit detection separate from hang detection;
  - never restart the real hub on existing storage before Michael's recovery;
  - draft, but don't post, a coordination message to Michael.
- **What was built:** `plant-supervisor` in C, with fork/exec, `waitpid` and `pselect`.
  - Each child gets its own process group, so Ctrl-C reaches only the supervisor, which stops the captures before the hub.
  - A `flock` lock and an atomic state marker.
  - Restart backoff, and a text log with LIVE/SIMULATED labels and monotonic times.
  - It detects exits and signals only: **no hang detection** until the heartbeat contract is agreed with Michael.
  - `NAME:once` disables restarts. **The hub must run as `hub:last:once`** until recovery (#27) is merged and its integration reviewed.
- **Agent-introduced bugs, caught before any commit:**
  - **By mutation testing:** a test that couldn't tell the stop being noted before or after reaping. Made deterministic with SIGSTOP and zombie waits.
  - **By memcheck:** a stop deadline computed from a stale clock read.
  - **By the fresh-context reviewers:** both blockers, below.
- **Review round 1** (the first reviewer was stopped by accident and replaced): two blockers.
  - **B1:** a child could swallow its parent-death SIGTERM and run orphaned.
  - **B2:** a program that had already run was abandoned forever if one restart found the binary missing mid-rebuild.

  Also S1–S3 and N1–N7. All were fixed except N5, the design.md heartbeat wording, which is left for Michael because his PRs edit that file.
- **Review round 2**, at my request:
  - it confirmed by experiment that B1 and B2 are resolved;
  - it found the ASan-only test cleanup safe;
  - it found a real exit-status bug: SIGPIPE killed the supervisor (status 141) when its output went to a closed pipe;
  - plus an inherited blocked SIGTERM and some nits.

  Each fix has a test that fails when the fix is reverted.
- **Test-only problems I asked Claude to prove rather than assume:**
  - **LeakSanitizer tracer strays.** "Disabling leak detection makes it go away" wasn't proof. Claude showed directly that the stray is LeakSanitizer's exit-time tracer (it is the fake child's `TracerPid`), and the reviewer added controls that isolate it. A later 1-in-10 ASan failure turned out to be the same tracer ending by SIGKILL. The ASan-only cleanup reaps only unregistered fake-child processes that ended in one of those two ways. Mutants that leak real supervisor children still fail under ASan.
  - **After a reboot,** apport's core pipe made each deliberate crash take about 1 s, which broke the crash-restart test's 1 s reset window. The crashing test children are now not dumpable, and an abort takes 3–5 ms.
- **Mutation testing, final:** 17 of 18 caught. The survivor is **S1** (restore the signal mask before the handlers): it was verified **by manual injection only**, with no automated test, because the window can only be reached by injecting a signal.
- **Evidence, on my desktop only** (x86-64, Linux 7.0, GCC 15.2.0), on the proposed commit content, based on `main` 3fb5df4:
  - `make`, `make test`, `make asan` and `make memcheck` all exited 0;
  - 20 test programs passed, with no sanitizer reports, and 76 of 76 Valgrind summaries were clean;
  - the supervisor process test passed 20 of 20 normal repeats and 30 of 30 ASan repeats with leak detection on.
- **Process notes:**
  - #21, #23, #24 and #26 merged while I worked, so the uncommitted work was backed up privately and moved onto the new `main` (a `Makefile` merge, verified line by line).
  - A sync step once continued past a failed check, because `exit` inside a piped `while` loop doesn't stop the script. I interrupted it, and the step was rewritten to stop on failure.
  - The coordination draft for Michael is saved privately and not posted.
- **Limits:**
  - no hang detection;
  - no hub restart until recovery is reviewed;
  - no Pi, live-sensor or soak run;
  - the macOS path is not compiled or tested;
  - whether systemd could replace mechanism E is unchecked against the course brief.
- **Transcripts:** the raw session transcripts and the reviewer agents' transcripts are kept unedited, with SHA-256 checksums, in a private folder outside the repository. **They are not committed,** because the session metadata contains my personal email and this repository is public. The continuation session's copy is a checkpoint.

## Episode: heartbeat hang detection, capture heartbeats and the systemd unit (M4), 2026-12-03

- **What I asked:**
  - build heartbeat-based hang detection before the soak, but first post the exact shared contract on #32 for Michael's agreement, with proposals clearly labelled;
  - build only the supervisor side and hardware-free tests until he agrees, in a branch separate from #32;
  - keep refused logs on bounded-backoff retries, leave the file untouched, log the degraded state, and ask Michael to confirm that;
  - prepare and validate a systemd unit after checking the supervisor's real exit codes, leaving installation to Michael;
  - after Michael agreed on #32, finish the capture sender under the agreed contract, with the hub sender left to Michael;
  - keep fake-child tests, real capture code tests and the pending Pi checks clearly apart, and show the diff before any commit.
- **Agreement:** on #32 (issue comment 7391333085), Michael agreed to:
  - heartbeat contract v1, keeping the 60 s and 30 s deadlines;
  - the restart backoff and the degraded/recovered logging (the refused-log policy);
  - the systemd setup.

  He writes the hub sender, and wants `hub:last:once` removed before the soak. The wording changed from PROPOSED to agreed only for those items; the capture rates are still PROPOSED.
- **What was built** (branch `jesse/supervisor-heartbeat`, based on #32's `be63817`):
  - `ipc/heartbeat`: a 16-byte message with checks and reassembly, and no I/O.
  - **Supervisor:** `NAME:hb=ROLE` gives the child a non-blocking pipe as fd 3 plus `--heartbeat-fd 3`. It finds a hang at the deadline, then sends SIGTERM, SIGKILL after the stop timeout, and restarts with `end=hung`. It also logs `child_degraded` after 3 failures in a row and `child_recovered` after 300 s.
  - **Capture:** `capture_hb_pipe` wraps the existing sink, so `capture_run` is unchanged. It sends STARTING and OK as OK, and DEGRADED as DEGRADED. Write errors follow the contract: EINTR retry; EAGAIN log and skip; EPIPE, other errors or a short write log and exit 1. `--heartbeat-fd` limits `--tick-ms` to 20 s.
  - **`deploy/systemd/plant-monitor@.service` and its README:**
    - `Restart=on-failure`, with no restart for exit 2;
    - `KillMode=mixed`, `TimeoutStopSec=45s`, no network;
    - the log is opened by a small `sh -c … exec` running as the user;
    - still `hub:last:once` and no `:hb`.
- **Bugs caught before any commit:**
  - **By my own tests:**
    - the first deadline was counted from before `fork`, so a child lost its fork/exec time;
    - two timing tests could flake;
    - a descriptor check was measured at an unstable moment, which a mutation run exposed.
  - **By the round 1 review** (no blockers):
    - `child_recovered` could be skipped;
    - no test showed that deadlines wake the loop;
    - `StandardOutput=append:` would create a root-owned log, possibly before its folder existed;
    - the crash case was undocumented.
  - **By the round 2 review** (no blockers): a tick longer than 30 s would get a healthy `:hb` capture restarted, shown by running it.

  All fixed, with tests, except as recorded in `docs/reviews/M4-supervisor-heartbeat-agent-review.md`.
- **Evidence kinds, kept apart. All are SIMULATED and from my desktop:**
  - **fake-child tests:** scripted heartbeats to the real supervisor;
  - **sender unit tests:** scripted write errors and a real pipe;
  - **real capture code with fake I2C:**
    - `capture_run`, the sender and a real pipe, decoded by the supervisor's reader;
    - the real `plant-capture` main built as `test-capture-sim` with a fake failing device and **no `i2c_linux.c` linked**, run under the supervisor with `:hb=soil`: valid first heartbeat, DEGRADED without a restart, then SIGSTOP → hung → SIGKILL → restarted;
  - **systemd:** `systemd-analyze verify` on a copy, and a `systemd --user` test unit generated from the real file with fake children. Results: restart after `kill -9` in about 10 s with `previous_run=unclean`; ordered stop, `inactive`; exit 2 not restarted; log and folders owned by the user.
- **Mutation testing:**
  - supervisor side: run 1 caught 12/14 and run 2 caught 13/17, and the gaps were closed. The one survivor is the end-of-run recovery fallback, which no test can reach without injecting a missed wakeup;
  - capture side: 12/12 caught.
- **Still pending:**
  - **Pi:** the real `plant-capture` binary with sensors; hub recovery under the supervisor; installing the unit; `kill -9`, reboot and stop of the service; the crash case for a slow hub.
  - **Michael:** the hub sender; the `docs/design.md` wording; installing the unit.
  - **Not claimed:** no Pi, live-sensor or soak result.
- **Transcripts:** the raw session and reviewer transcripts are kept unedited, with SHA-256 checksums, in a private folder outside the repository. **They are not committed**, because the session metadata contains my personal email and this repository is public.
- **After the first commit (`2f2e17d`) and #33, same day:**
  - **Prompts (summarized):** commit and push the heartbeat work; open it as a draft PR on top of #32; fix Michael's Makefile conflict and the outdated hub instructions on #32, and carry them into this branch; reply to Michael. After two SSH timeouts: resume from the saved state without duplicates. Then make the tests pass both normally and under `nohup`.
  - **#32:** `main` (#27–#31) merged into `jesse/supervisor-core`, keeping every Makefile line from both sides; the hub `:once` text updated now that recovery is merged. Both are merged into this branch.
  - **Heartbeat deadline fix:** `test_hb_kill` aborted once under Valgrind. The SIGKILL timeout runs from the detection time, but the test measured from the `child_hung` line's later write time. `child_hung` now logs `detected_mono_ns` and `kill_due_mono_ns`, and the test checks against them exactly.
  - **Test-environment fix, separate:** a check run started under `nohup` failed `test_sighup`, because P inherited SIGHUP as ignored, which the supervisor keeps by design. The tests now give P a controlled signal state (`p_signal_start`), and the SIGHUP test is split into a stop case (SIG_DFL) and an inherited-ignore case (SIG_IGN). Production code is unchanged, and nothing is skipped.
  - Details and results: `docs/reviews/M4-supervisor-heartbeat-agent-review.md`.
- **Michael's review of #33 and the restart/logging audit (2026-12-03, after #32 merged as `9b3065c`):**
  - **Prompt (summarized):** fix Michael's two review points (an invalid `--heartbeat-fd` exits 2; `mono_ns` on the heartbeat pipe log lines, never invented), add regression tests, audit for restart loops and repeated logging, retarget #33 to `main`, run the checks and a fresh-context review, then commit, push, update #33 and reply.
  - **Done:** #33 retargeted to `main` (no conflicts: `main` only gained #32's merge commit); both of Michael's fixes, with unit and process-level tests.
  - **Audit bug, fixed:** the supervisor read heartbeat pipes until empty, so a writer faster than the supervisor could starve its stop and deadline checks. Reproduced with a Valgrind-slowed supervisor (SIGTERM ignored for over 61 s). Reads are now capped per pass, with a deterministic test using a never-dry fake `read`.
  - **Counters:** malformed-message counts are now summarised in `child_exit` and the periodic heartbeat line.
  - **Proposed only:** a watchdog, log retention, rate limits (P1–P3).
  - **Mistakes during the work, both corrected:** my mutation cleanup missed a leftover process (the reviewer found it); a too-broad `pgrep -f` matched and killed my own shell once.
  - Details: `docs/reviews/M4-supervisor-heartbeat-agent-review.md`, round 3.
- **Integration testing (2026-12-03, desktop, SIMULATED; not committed):**
  - **Prompt (summarized):** test merged `main` separately from `main` plus the pending PRs, in two clean worktrees, with simulated crash/restart, heartbeat, degraded-state, shutdown, storage-recovery and soak-tool scenarios. No merge, push, service install or hardware.
  - **Trees:** `main` `9b3065c`; `main` + #33 = `54f0a1d` (the merge tree equals #33's). The hub heartbeat sender has no branch yet (pending, Michael's).
  - **Results:**
    - `main`: all four make targets exit 0.
    - `main` + #33: round-3 results reused; same code, proven by file times.
    - Both trees: the scenarios passed. Crash restarts, a hang found and restarted, degraded captures not restarted, storage recovery and refusal with backoff, ordered stop, `storage-dump` PASS, and soak-report cross-checks matching after a fault-free run.
  - **My mistake:** the first `main` scenario run was invalid because of a bug in my own script; it was kept and labelled.
  - **Integration problem:** captures start before the hub, so each capture's first reading is dropped at every start. Fix proposed, not made.
  - **Evidence:** `private-backups/2026-12-03-heartbeat-followup/integration/`.
- **Start-order fix (2026-12-03):**
  - **Prompt (summarized):** apply the hub-first start order and update the README examples; test that the hub starts first but stops last; no buffering, no change to the no-queue design; document that this reduces the race without guaranteeing it.
  - **Done:**
    - The unit and README list the hub first, with the limitation documented.
    - `test_hub_listed_first` was added.
    - Desktop measurement, 10 runs each: hub first gave 0 dropped first readings; captures first gave 2 per run. All runs stopped the hub last.
    - Checks: see the review record.

## Episode: read-only Cockpit page, a revised plan and two review blockers (M5), 2026-12-06

- **Prompts (summarized):**
  - Plan a private, read-only monitoring dashboard reachable through Tailscale.
  - Then the correction: a custom Cockpit page like my other Cockpit managers. It must reuse the logs and `storage-dump`, have no controls, label LIVE/SIMULATED, stale/current and accepted/stored, and bound polling and log reads.
  - Inspect the Pi over SSH, read-only.
  - Verify that the exporter's sandbox really blocks writes and signals.
  - After Michael approved: implement it within the isolated, read-only scope, and record the Tailscale exception.
- **Revised plan:**
  - The first plan was a standalone web dashboard; I replaced it with a Cockpit page.
  - The first sandbox in the plan relied on running as the product's user with read-only mounts. My sandbox test showed that a same-user process could still `flock` `hub.lock`, connect to `hub.sock` and deliver a fake reading, and send `SIGSTOP`. The plan was corrected (`PrivatePIDs`, a syscall filter, `PrivateNetwork`) before any code was written.
- **My decisions:**
  - Tailscale-only access is recorded as a team exception to the "LAN-only" wording, **not** as instructor approval (`docs/design.md`, `deploy/cockpit/README.md`).
  - The completed soak is shown with its readings labelled STALE until a fresh run is separately authorized.
  - Nothing on the Pi changes until the PR is reviewed.
- **Pi inspection (read-only):**
  - No Cockpit installed; the product unit is disabled; logs are 0700/0600; `~/plant-monitor` is clean at `v0.1.0`.
  - The soak logs were copied with `noatime` and verified against the #39 manifest. The copies stay outside Git.
- **Fresh-context review:**
  - It found 2 blockers that I had missed:
    - readings stayed CURRENT when the exporter died;
    - an empty `tailscale ip` in the install step would have opened Cockpit on every interface.
  - It also found 10 should-fix items. All are fixed or documented, with regression tests: `docs/reviews/M5-cockpit-dashboard-agent-review.md`.
- **Agent mistakes during the work, caught by tests:**
  - an exporter write line the read-only lint did not accept;
  - test expectations with the wrong field order.

  In both cases the test was right or was corrected; no check was weakened.
- **Results (WSL):** `make interface-test` (lint, Python 23/23, Node 14/14), `sandbox_check.sh` OK, `systemd-analyze verify` OK, `make` and `make test` exit 0.
- **Pending on the Pi:** the `MODE=system` sandbox check, the page in a browser, heartbeat and catch-up timing, and the installation. All need Michael's review first.
- **Transcripts:** the raw session and reviewer transcripts are kept unedited in a private folder outside the repository, as before.
- **Michael's review of #41 (2026-12-07, `208d518`, changes requested):**
  - **Prompt (summarized):** address each requested change with tests, preserve the frozen product, permissions and evidence, record the results, push to the branch, and ask Michael for a re-review without approving our own PR.
  - **What he found that the agent review had missed:**
    - the "dead exporter" fix still trusted the first snapshot a newly opened page read;
    - `storage-dump` blocked snapshot writes for up to 60 s.

    Both are fixed with regression tests, and a mutant of each fix fails its test.
  - **Also done:**
    - abandoned dumps are tracked and reaped, with at most one;
    - `STORAGE_DUMP=` lets the Pi sandbox check use the unit's exact binary;
    - the soak-reader error paths are logged.
  - **His decision, left open:** whether he confirms the Tailscale exception, and whether it goes into `CLAUDE.md` or to the instructor. The docs now say his confirmation is pending; `CLAUDE.md` is not edited.
  - Details: `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 2.
- **Pi sandbox check found a test gap (2026-12-07):**
  - **What happened:** the Pi's system manager (systemd 257) refused `RestrictAddressFamilies=none` as a transient property, and the old check still printed OK.
  - **Prompts (summarized):** investigate why, verify the supported way to enforce the setting, update the unit and test consistently without weakening isolation, explain which restriction actually blocked sockets, and give a reviewed commit with retest commands. No deployment, and no changes to the product or evidence.
  - **A correction from Jesse:** he rejected my first diagnostic command (nested quoting, unguarded paths). I rewrote it with guarded paths, a check that `XDG_RUNTIME_DIR` is owned by this user, a probe in its own file, and a cleanup limited to that one unit.
  - **Decisions:**
    - keep the documented `none` in the unit, and test with real temporary unit files instead of `systemd-run -p`;
    - do not use the undocumented two-line allow/deny spelling;
    - verify by behaviour (EAFNOSUPPORT), because `systemctl show` cannot tell `none` from no restriction.
  - **Fresh-context review:** no blockers; 3 should-fix items about interruption, unrelated verify warnings and path safety, all fixed and tested (interrupt runs leave nothing behind).
  - Details: `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 3.
- **Pi rerun and preservation check (2026-12-07):**
  - **Prompts (summarized):** guide the read-only preservation check one step at a time, as a saved script that reports every failure explicitly and never rewrites the baseline; identify the `run-*` units without stopping anything; record the results on #41 and request Michael's re-review; no installation or deployment.
  - **Results, as Jesse reported them:** the `MODE=system` sandbox check passed at `6cef52f`; the preservation script ended `RESULT: 0 failed check(s)`, exit 0; the 5 `run-*` units are mounts under `/run`, with no `run-*` services or sandbox units.
  - **Mistakes I made and corrected:**
    - I labelled the `run-*` count "transient units", but the pattern matches mounts too. The label is corrected in the script, on #41 and in the review record.
    - Several of my step 4 command blocks reached Jesse broken (a cut-off start, an unmatched brace). Jesse asked for a saved, `bash -n`-checked script instead.
    - I dated round 3 a day late; it is corrected to 2026-12-07.
  - **Not done:** I did not see the raw Pi logs, and the record says so. Cockpit is not installed.
  - Details: `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 4.
- **Michael's re-review of #41 (2026-12-08 UTC, `6b77224`, changes requested):**
  - **Prompt (summarized):** fix the shallow copy in `DumpWorker.view()` with a regression test that fails on the old code; make `note_error` thread-safe with a small lock held outside I/O, and test it; record Michael's agreed Tailscale exception in the README, `design.md` and `CLAUDE.md`; run the tests and a focused fresh-context review; prepare the browser and timing checks before merge as an isolated PR deployment; no merge, and no claim that the Pi checks are done.
  - **Mistakes I made and corrected:**
    - my first race test passed on the old code (the GIL hides the race), so it could not prove the lock. The rewritten test lines up two threads and fails without the lock;
    - a stray no-op command stopped my first edit;
    - I ran the local exporter with a storage interval below its minimum.
  - **Fresh-context review:** no blockers. It found 6 should-fix problems, mostly ways the new timing tool or README could falsely pass, and all are fixed, with negative tests for a pause, a broken dump and a restart.
  - **Correction of an earlier plan:** the browser and timing checks were planned for after merge. Michael requires them before merge, so the README now describes an isolated, runtime-only PR deployment.
  - **Not done:** nothing has been installed on the Pi or run there for this round.
  - Details: `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 5.
- **Failed Pi timing run at `416f1b6` (2026-12-08):**
  - **Prompts (summarized):**
    - investigate the snapshot stalls and the dump timeout read-only first, without weakening the 15 s freshness requirement or raising timeouts;
    - measure memory honestly on a kernel with `cgroup_disable=memory`, with no kernel change or reboot;
    - stop only the exporter and check preservation;
    - record the failure on #41, fix with regression tests and review, and give a consolidated retest;
    - no merge, and the product is not started.
  - **Findings:**
    - catch-up was bounded by bytes, not time;
    - under the 5% CPU limit that made ticks outlast 15 s on a slower CPU, and a dump started during catch-up missed its deadline;
    - my timing check had a false PASS: it judged the dump only by the last snapshot;
    - `MemoryMax=` isn't enforced on the Pi.
  - **Mistakes and corrections:**
    - an early code comment said the dump failure was "seen on the Pi" when only the desktop emulation had shown it; corrected;
    - Jesse rejected my first mutation runner (a shared folder deleted unguarded, and `grep` deciding the result). The rewrite uses a fresh `mktemp -d` per run, guarded cleanup, `pipefail`, a timeout, and unittest's exit status.
  - **Fresh-context review:** two passes. One blocker (a missing log could block dumps forever) and five other problems, all fixed.
  - **Not done:** the Pi retest. No measured Pi values are recorded, because only summaries were pasted.
  - Details: `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 6.
- **Local-network access (2026-12-08):**
  - **Prompt (summarized):** let Michael reach Cockpit on his local network, keep Tailscale access, push and merge, usable on the Pi right away.
  - **Decision (Jesse):** the Pi is on Michael's network; the whole LAN may reach the Cockpit login.
  - **Change:** an optional `zz-lan.conf` listener (the name must sort after `listen.conf`, whose empty `ListenStream=` would otherwise wipe it) and `plantmonitor` in `/etc/cockpit/disallowed-users`. No port forwarding; still no wildcard listener.
  - **Not done by the agent:** the merge. `CLAUDE.md` requires Michael's approval, and his review requests changes; he is asked to agree to the LAN change and merge.
- **Retest and LAN setup (2026-12-08):**
  - **Reported by Jesse:** the retest of `d374039` passed; the LAN setup passed; preservation passed after it.
  - **Not available:** raw logs were not pasted, so no measured values are recorded.
  - **Agent:** added an inspect-first mode, a typed restart confirmation, no repeated steps and exact rollback to `pm-pr41-lan.sh`. Documented that memory is measured but not cgroup-enforced, and that the exporter unit is runtime-only.
  - **Pending:** browser checks (Jesse over Tailscale, Michael over the LAN) and Michael's re-review; not merged.
- **Readable readings (2026-12-08):**
  - **Request:** lux and soil counts with only the existing calibrated interpretation; latest valid apart from latest failed; historical data never shown as current; proposal first, then tests, desktop emulation, a brief Pi check, and preservation.
  - **Mistakes and corrections:**
    - a ×1000 error in the lux-hours conversion, caught by the new test;
    - deleted one emulation's output before reading it; reran with the output kept.
  - **Fresh-context review:** two passes; 3 should-fix items and 3 nits fixed.
  - **Not done:** the Pi deployment and the browser checks.
  - Details: review record, round 8.
- **Brightness bands and soil calibration (2026-12-08):**
  - **Request:** readable light bands, and a relative moisture % only from measured dry and wet references; proposal first.
  - **Agent findings:** no suitable soil references exist anywhere, so the page shows "Calibration needed". A future percentage is to come from Michael's hub analysis; the page only displays it. Bands are sourced from the Wikipedia "Lux" reference table.
  - **Review:** two passes; 2 should-fix items and 4 nits fixed.
  - **Not done:** the Pi deployment and the browser checks.
- **Finishing #41 (2026-12-08):**
  - **Prompt (summarized):** record Michael's relayed agreements (authenticated LAN and Tailscale access, product offline-capable; no soil % until calibrated); check #41 and #42; finish the review and deployment checks from existing evidence; no merge.
  - **Found:**
    - #42 was already merged by Michael after he dismissed our changes-requested review, citing "Jesse approves merge, via discord". Jesse says he did not approve the unseen revision. This is recorded, and nothing was changed on `main`.
    - #41 merges cleanly with the new `main`.
  - **Final consistency review:** 1 blocker (a browser step expecting UNKNOWN), 4 should-fix items and 2 nits, all fixed.
  - **Pending:** the page redeploy, browser checks, Michael's confirmation and his review.
- **Page redeploy and Tailscale browser check (2026-12-08):**
  - **Reported by Jesse:** the `4d1f5e3` page deployment passed (0 failures, exit 0); the exporter was not restarted; snapshots kept updating; all 10 soak checksums matched; the updated page works as expected for the viewer over Tailscale.
  - **Recorded as reported;** browser items he didn't name stay pending, and Michael's LAN results must come from him.
- **Browser observations, Tailscale (2026-12-08):**
  - **Reported by Jesse:**
    - the page loads; product inactive and disabled, with the "not running" banner;
    - light 644.167 lux, band "moderate"; soil 925 raw_counts, "Calibration needed";
    - both readings STALE at 1 d 22 h, with no earlier-boot label (same boot);
    - failed rows "none in this run"; snapshot #8754 fresh; the historical label shown.
  - **Unchecked, by his statement:** the certificate, console errors, a refused `plantmonitor` login, the exporter-stop banner.
  - **Recorded as reported.** The first paste was an unfilled template, so nothing was recorded from it.
- **Browser console (2026-12-08):**
  - **Reported by Jesse:**
    - repeated "Permissions policy violation: unload is not allowed in this document" (`cockpit.js:6`, `shell.js:104`);
    - a 404 for `shell/assets/fonts/RedHatText/RedHatTextVF.woff2` (`shell.min.css:1`);
    - the dashboard renders and updates.
  - **Recorded as not clean.** Our page has no unload handler and no font URL, so both errors come from installed Cockpit files. Package attribution on the Pi is pending a read-only check, and no policy was weakened.
- **Exporter-stop check findings (2026-12-08):**
  - **Reported by Jesse:**
    - the final-check script exited 0, restored the exporter, and preservation passed (10/10);
    - but its "snapshot updating" PASS compared a traceback with seq 3;
    - after the restart, the process rows said running while the log was still being replayed;
    - while stopped, the page showed UNKNOWN / CHECKING EXPORTER and "snapshot file not found", with no banner.
  - **Fixed, with tests:**
    - the private script's check (valid JSON, integer seq, strictly increasing);
    - page only: catching-up, unit and exporter-not-current labels for process rows, and an "exporter not running" banner for a missing snapshot.
  - **Unchanged:** the exporter and unit; the product and soak evidence untouched.
  - **Still unconfirmed:** the certificate (not inferred from pressing Enter) and the refused login.
- **Final checks (2026-12-08):**
  - **Reported by Jesse:**
    - the certificate matched; the `plantmonitor` login was refused (`pam_listfile`);
    - after the `5b56de5` redeploy, the page showed STALE readings, exited process rows and a fresh snapshot;
    - in a manual exporter stop, the banner appeared and cleared and the catch-up rows were labeled as history (no times measured; the script log says the structured step was skipped);
    - final preservation: 0 failures, exit 0.
  - **Recorded as reported.** Jesse's side is complete; the console warnings and access-policy limits remain; Michael's results are pending.
