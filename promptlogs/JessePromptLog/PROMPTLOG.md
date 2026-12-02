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
