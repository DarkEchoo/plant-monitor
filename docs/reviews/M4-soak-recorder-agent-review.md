# M4 soak recorder: fresh-context agent review

**Change reviewed:** the 48-hour soak recorder `plant-soak-recorder`:
- Headers: `include/soak/proc_sample.h`, `event_tail.h`, `recorder.h`, `recorder_args.h`.
- Source: `src/soak/proc_sample.c`, `event_tail.c`, `recorder.c`, `recorder_args.c`, `recorder_linux.c`, `recorder_sys.h`, and `src/soak_recorder_main.c`.
- Tests: `tests/test_soak_parse.c`, `test_soak_recorder.c`, `test_soak_linux.c`.
- Also `Makefile` and `docs/design.md` ("48-hour test records").

It implements the recorder that `docs/design.md` plans for the 48-hour test. It is written in C, by team decision on December 2.

**Reviewer:** a fresh-context Claude Code subagent with no session history.
- It received the requirements, the file list, and the safety rules: never open `/dev/i2c-*`, never run `plant-capture` or `sensor-diag`, never signal processes it did not start, and work only in new folders it creates.
- It had read-only instructions for the worktree, and built and ran everything in its own copies.

**Date:** 2026-12-02. **Machines:** Michael's Mac (portable targets) and the project Raspberry Pi 3 B+ (`make`, `make test`, `make asan`, `make memcheck` in its own new folder).

This agent review does not replace Jesse's review.

## Verdict

Approve with fixes. No blockers. Five should-fix items and seven nits.

## Findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| S1 | **The counter totals could be over-counted.** A counter going down with no start event was banked as a restart. With two writers interleaving in one log, every alternation was banked again. The reviewer fed two `hub_sink_open` lines and then `sampled` = 10, 3, 11, 4, 12, 5, and got a total of 38. The two writers' last values add to only 17. So the "lower bound" claim was false. | **Fixed.** We reproduced it first: our own program also printed `total sampled=38 unexpected_resets=3`. A drop with no start event is no longer banked. A duplicate process of the same role (`soak_tail_mark_duplicate`) or an unexpected drop now marks the totals not valid for the rest of the soak (`valid=0` in the `counters` line); the line counts stay valid. The new `test_two_writers` replays the reviewer's sequence. The existing test's expected totals after an unexpected drop changed from 18/4 to 13/3, because that test was checking the banking this finding removes. |
| S2 | **Totals include whatever a log held before the recorder started.** For example, a practice run's lines in the same file would be counted. | **Fixed in part, and documented.** The `start` line logs each followed log's size (`<source>_log_start_bytes`, or `none` with the errno). `docs/design.md` now says each soak starts the programs on new, append-only logs. Tested in `test_logs`. |
| S3 | **`test_soak_linux` failed if a real `plant-hub` was running,** and its fake hub would show up in a real soak as a duplicate. | **Fixed.** Program names are now part of the config (`soak_programs`, with `soak_default_programs` for the real recorder). The Linux test looks only for `soaktest-*` names, and its `/bin/sleep` runs as `soaktest-hub`. A test run and a real soak can't see each other. `test_classify` checks custom names both ways. |
| S4 | **Race in the SIGTERM test.** The parent could signal the child before the child had blocked the signal. | **Fixed.** `run_child` blocks SIGTERM and SIGINT before `fork`, so the child inherits the mask, then restores the parent's mask. |
| S5 | **The CPU-share edge cases were untested.** Mutants that removed `cpu_went_down`, or turned `<=` into `<` (a divide by zero when no time passes), both survived. | **Fixed.** The new `test_cpu_edges` covers both cases. Both mutants are now caught. |
| N6 | **A role could show `missing` when a cmdline read failed,** even though that unreadable process might be it. | **Fixed.** When any cmdline could not be read, an absent role is `unknown`: no `missing` line, and no missing count. The new `test_cmdline_error_is_unknown` makes one cmdline fail with `EACCES`. |
| N7 | **The data label could differ within one sample,** because the logs were read after the process lines. | **Fixed.** The logs are read at the start of the sample. The new `test_label_and_duplicate_writer` checks that the first sample's `sample` and `duplicate` lines are SIMULATED. |
| N8 | **A replaced or cut log is reread from byte 0, so it can double-count.** The inode branch was untested. | **Documented and tested.** `docs/design.md` and `event_tail.h` say the logs must be appended to. The new `test_log_replaced` renames a longer file over the log. |
| N9 | **The `missing_samples` reset was untested.** | **Fixed.** `test_restart_and_pid_reuse` checks that the count starts again at 1 after the process was seen. |
| N10 | **SIGHUP was not handled,** so an SSH disconnect could kill the recorder with no `stop` line. | **Fixed.** `plant-soak-recorder` ignores SIGHUP (it writes only to its file). The design says to start it with `setsid`. SIGQUIT keeps its default action. |
| N11 | **A pending stop waited one extra sample** when the deadline had already passed. | **Fixed.** `real_wait_until` always calls `sigtimedwait`, with a zero timeout when the deadline has passed. |
| N12 | **Smaller issues:** paths with spaces break key=value; the `/tmp` check missed relative paths; pass messages didn't say what was faked; the supervisor's fork window. | **Fixed:** paths with spaces or control characters are refused. The new folder's `realpath` is checked and the folder removed if it is in RAM. The pass messages now say what was faked. **Documented:** the brief `supervisor=duplicate` between `fork` and `exec`. |

## What the reviewer verified

- **Parsing and identity:** `/proc/PID/stat` fields 3, 14, 15 and 22 are found after the last `)`. Status values are read in kB, and PID plus start time is used as identity.
- **Schedule:** the late-wakeup arithmetic is right (150 s late gives `missed_samples=2` and stays on the grid).
- **Error handling:** every fd is closed on every path. `none` plus an errno is used for every unreadable value.
- **Stop and exit codes:** the `sigtimedwait` stop works, and the exit codes are 0, 1 and 2.
- **Log formats:** the key and event names match `hub.c` (`store_open`, `heartbeat`, `final_counts`) and `capture_socket.c` (`hub_sink_open`, `hub_counts`). Gauges are left out of the counters.
- **Pi, before the fixes,** with no plant-* processes running:
  - `make`: exit 0.
  - `make test`: exit 0.
  - `make asan`: exit 0.
  - `make memcheck`: exit 0, with `ERROR SUMMARY: 0 errors` for every binary, including the soak tests and their forked children.
- **Mutation testing:** 8 mutants were killed and 6 survived. The survivors are covered under S5, N6, N8 and N9.

## Re-checks after the fixes

- **Mac:** `test_soak_parse` and `test_soak_recorder` pass.
- **Mutation check:** 26 planted bugs, including the reviewer's 6 survivors and new ones for S1, N6 and N7, were each caught by a failing test, not by a build error. That needed two corrections to the first runs:
  - Our first run was invalid and was discarded. `make` reused a stale mutated binary, because restoring the source left it older than the binary. The script now deletes the test binaries before each build.
  - Three mutants were rewritten. One was "caught" only by `-Werror`. One pattern no longer matched after a fix. One was badly written and changed nothing that ran.
- **Pi:** the full checks on the final tree are in `docs/reviews/M4-soak-recorder-pi-results.md`.
