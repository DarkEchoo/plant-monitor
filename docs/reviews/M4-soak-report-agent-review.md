# M4 soak report: fresh-context agent review

**Change reviewed:** the 48-hour soak report `plant-soak-report`:
- Headers: `include/soak/kv.h`, `report.h`, `report_io.h`.
- Source: `src/soak/kv.c` (the key=value reader, now shared with the recorder's `event_tail.c`), `src/soak/report.c`, `src/soak/report_io.c`, and `src/soak_report_main.c`.
- Tests: `tests/test_soak_report.c` and `tests/test_soak_report_main.c`.
- Also `Makefile`, `src/soak/event_tail.c` and `include/soak/event_tail.h` (moved onto `kv.c` with no change in behavior), and `docs/design.md` ("48-hour test records"). The docs change also corrects a #28 sentence that said the hub's boot-ID line was not built: the hub logs `event=boot_id` at startup.

It reads the recorder's log, the hub and capture logs, and the storage files, and reports CPU, memory, restarts, missing readings, recovery events, gaps, unreliable counts and sample-to-storage latency. It is written in C, like the recorder.

**Reviewer:** a fresh-context Claude Code subagent with no session history.
- It was given the requirements and the file list, and told to work read-only: no edits, no git changes, no SSH, and no hardware programs.
- It built and ran the portable targets on the Mac and kept its test inputs in its own scratch folder.

**Date:** 2026-12-02. **Machine:** Michael's Mac (portable targets). The Pi checks are in `M4-soak-report-pi-results.md`.

This agent review does not replace Jesse's review.

## Verdict

Two bugs, three risks and several nits. The reviewer showed both bugs by running the built program on small input files. Every finding below was fixed, except R3, which is recorded as a remaining risk.

## Findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| B1 | **One refused hub start made every time-based value unknown.** The hub logs `hub_start` before it takes its lock and logs its boot ID. So a second hub refused by the held lock (or a supervisor restart that hits it) added a start with no boot ID. The report then said `hub_boot=unknown`, and planned totals, the lost/unknown split and latency became unknown for the whole soak. | **Fixed.** Only hub runs that opened storage (`store_open`) must have logged the recorder's boot ID, because a run refused before that stores nothing. A start with no boot ID is its own finding, `hub_start_without_boot_id`. The new `test_refused_hub_start` adds a refused start to a clean run and checks that its latency and planned totals stay measured. |
| B2 | **With no storage, the report invented lost readings and real zeros.** With a capture log but no `--store` (or one that failed), every sample was called `lost`, and the gap counts printed as 0. With storage but no capture log, every record became `stored_without_sample`. | **Fixed.** Storage is known only if some was given and every file was read. The capture log is known only if it was read and had lines. If either is not known, the join (`matched` … `stored_without_sample`) is `unknown`; without storage, the losses are `unknown` too, and latency is `unknown reason=no_store`. A missing storage input is a `no_store` finding. The new `test_missing_inputs` covers both cases. In `test_io`, the report with one unreadable storage file now expects `unknown`, and a second report from the readable files alone checks the join values that report used to check. |
| R1 | **A capture restart could be read as a gap within one run.** A restart was assumed only when the source number repeated or went down. A new run whose first saved number was above the old run's last number (for example 3 then 6) was called a gap of 2 within one run. | **Fixed.** Gaps are now found when the report is written, in storage order. A `hub_sink_open` logged between two stored readings marks a new run: a restart, with the new run's readings before its first saved number counted as missing (the design's rule). Restarts are also counted at least once for each extra run in the capture log, so a restart with nothing stored between still counts. The new `test_restart_at_run_boundary` covers the reviewer's case, a restart with nothing stored, and a run that opens at the same time as its first reading. |
| R2 | **`lost` could be claimed for a reading still in flight.** If the hub was still running, or its last lines were lost, a reading taken just before its last sync could still be in its batch. | **Fixed.** A sample with no record is `lost` only if every hub run has logged its exit; otherwise it is `unknown`. The new `test_hub_not_finished` covers it. Two tests that check `lost` now include the hub's exit line. |
| R3 | **Format drift.** The tests hand-write the hub and capture lines, so a future change to their formats would not fail these tests. The reviewer checked every key the report reads against the real `fprintf` formats, and all of them match today. | **Not fixed; recorded.** Feeding the real log functions' output into the report would mean linking the capture and hub code into this test. Instead, the report is checked against the real logs of the #28 live run (see the Pi results). |
| N1 | Times printed as 0 when a recorder line had `mono_ns=none` (instance first/last times, missing-period times). | **Fixed.** They print `none`. Tested in `test_odd_lines`. |
| N2 | If keeping a storage file's outcome ran out of memory, its read error was dropped, so the exit status could be 0. | **Fixed.** The error is kept as a flag, and the report shows a `store_files_not_listed` finding. This path needs an allocation failure, so it is not tested. |
| N3 | An unreadable `seq` was counted as a gap, and the next good `seq` was counted again. | **Fixed.** The expected number moves past the unreadable one. Tested in `test_odd_lines`. |
| N4 | `no_time` added sample lines and records together, so one reading with no time could count twice. | **Fixed.** Split into `sample_no_time` and `stored_no_time`. |
| N5 | `c > p + 1u` could wrap at the largest 32-bit source number. | **Fixed.** The numbers are compared as 64-bit values. |
| N6 | Some functions shared one comment, and `put_opt` had the wrong one. Some local names had no unit. | **Fixed.** Each function has its own comment. The time locals in the rewritten code end in `_ns`. |
| N7 | The Makefile's report headers left out `include/storage/crc32.h`. | **Fixed.** |
| T1 | `soak_report_main.c` was untested: exit statuses 0, 1 and 2, a repeated option, a missing value, a bad interval, and a failed stdout. | **Fixed.** The new `tests/test_soak_report_main.c` runs the built program with each case and checks its exit status. It is part of `make test` and `make memcheck` (with `--trace-children=yes`). |

## Found by our own checks, not by the reviewer

- **`qsort` with a NULL array.** On the Pi, `make asan` stopped at `report.c` with "null pointer passed as argument 1": `qsort` was called with 0 elements on an array that had never been allocated. Each `qsort` call is now skipped when it has nothing to sort.
- **Boot IDs that were not logged.** Our first version compared times whenever no boot ID differed, even when none had been logged. `docs/design.md` says a record is measured only when both boot IDs match. A missing ID now gives `unknown` with `reason=boot_id_missing`, while a different ID means a reboot (`reason=boot`). A `boot_id=none` line counts as missing, not as different.
- **Planned totals were one short.** Checked against the #28 live run, the report said `planned=19` for light. The capture sampled every 10 s from 0.18 s into the 198.2 s window, so there were 20 slots: the 19 stored readings and the 1 that the time gap estimates as missing. Soil had the same problem (`planned=3` with 4 attempts). Planned is now the number of intervals that start in the window, rounded up, which still gives exactly 17,280 and 2,880 for 48 hours. Our first hand-written expectation had used the same floor and was wrong too. It now expects 31 and 6, with the reason written next to it. The new `test_planned_48h` checks 17,280 and 2,880, and one more of each for one more nanosecond.
- **The recorder's `UNKNOWN` label.** The recorder writes `UNKNOWN` before it has read a labeled line, which is not the same as a line with no label. Those lines are now counted as `unknown_label`.

## Mutation check

We changed the report code by hand in 56 small ways (comparisons, limits, conditions and removed lines in `report.c`, `report_io.c`, `kv.c` and `soak_report_main.c`), rebuilt, and ran the tests once for each change. Mutants that broke the build don't count as caught.

- **Result:** 55 of 56 were caught.
- **The one survivor:** ignoring a failed `fclose(stdout)` at exit. After the report has been written and flushed, the tests can't make the close itself fail. A write failure is caught earlier and is tested.
- **The recorder's 26 mutants from #28** were run again after `event_tail.c` moved onto `kv.c`. All 26 are still caught.

## What the reviewer verified

- The keys and events the report reads match the real formats of the hub, capture and recorder logs. A key is matched only as a whole word, so `mono_ns` is not found inside `scheduled_mono_ns`.
- The `event_tail.c` refactor keeps its old behavior. `test_soak_parse` and `test_soak_recorder` pass unchanged.
- The latency is computed as `docs/design.md` defines it: the earliest covering sync at or after the record's time, with nearest-rank percentiles and no unsigned underflow.
- The recorder gap rules, the missing periods, the time-gap estimate, sequence breaks next to bad records, the recovery comparison, the data labels and the list caps are all correct.
- `report_io.c` closes its file on every path and records every read error.
- Under ASan and UBSan, the program read 100 KB of random bytes as every input without an error.
