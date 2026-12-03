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
