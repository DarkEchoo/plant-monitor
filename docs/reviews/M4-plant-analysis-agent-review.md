# M4 plant analysis: fresh-context agent review

**What was reviewed:** the working tree of `michael/plant-analysis` before its first commit, against `michael/soak-report` (#29):
- the new analysis module (`src/analysis/plant_analysis.c`, `include/analysis/plant_analysis.h`);
- the hub integration (`src/hub/hub.c`, `include/hub/hub.h`);
- the tests (`tests/test_analysis.c`, `tests/test_hub.c`, `tests/test_soak_report.c`);
- `docs/design.md`.

**Reviewer:** a general-purpose agent with no conversation context, on 2026-12-03. Read-only: it changed no files and touched no git state.
- **Asked to read first:** `CLAUDE.md`, `docs/design.md` and `docs/reviews/M4-sensor-calibration-results.md`.
- **What it ran on the Mac:**
  - the analysis and report tests;
  - a scratch copy of `test_hub` without the two `/dev/full` tests;
  - its own probes under ASan and UBSan.

**Verdict:** approve with fixes. It found no wrong expected values in the tests. It re-derived 4666 mlx-h, −138/h, −60/h, the 80%/79% coverage split, the 600 s age boundary, the 30 s and 180 s staleness boundaries, and the 352/353 and 794/795 soil bounds.

This review does not replace Michael's or Jesse's review.

## Findings and what was done

| ID | Severity | Finding | Resolution |
|---|---|---|---|
| B1 | medium | The "rolling 24 h" light total was hours `cur−23..cur`, with the current hour partial. Probe at constant 45 lx: the total dropped from 1,079,750 to 1,035,500 mlx-h and coverage from 99% to 95% within one minute at an hour boundary. Once a target is set, light near it would flip between ENOUGH and LOW every hour. `test_light_window` locked the behaviour in. | **Fixed.** The total is now the **last 24 complete hours** (`cur−24..cur−1`). The current hour is reported apart (`light_mlx_hours_this_hour`) and not judged. New test: constant 45 lx gives 1,080,000 mlx-h and 100% both 1 s before and 1 s after the 30 h boundary. All light tests now evaluate after the hours they test are complete. Header, design and the coverage note now say "24 complete hours". |
| B2 | low | Signed overflow (UB) in the trend rate for soil values above about 2.5 M counts. Not reachable through the hub (wire caps soil at 4095), but reachable through `plant_analysis_add`. The comment saying it fits was wrong. | **Fixed.** `plant_analysis_add` refuses (and counts as `out_of_range`) valid soil above 4095 and valid light above 54,612,500 mlx. Both limits are tied to the driver and wire constants with `_Static_assert` in `hub.c` (also N3). The comment now gives the real bound (below 2^54). Tests cover both limits and an invalid soil reading with a large rejected value. |
| R1 | low | With a failed clock read before `hub_close`, the close advice was evaluated at time 0, so a stale sensor looked OK. | **Fixed.** With `now_errno` set, the line is `advice=none reason=clock_unavailable` (plus the usual `mono_ns=none … mono_errno=`). Tested in `test_advice_timing`. |
| R2 | low | SOIL_ONLY and LIGHT_ONLY come before COLLECTING, so the remaining sensor may still be collecting. The design's restart sentence was not exact. | **Kept by design** (losing a sensor is the more important fact), and the docs now say so. The `light=` and `soil=` fields and notes always show the remaining sensor's state. |
| R3 | nit | Readings with TIME_UNAVAILABLE were dropped even when only the wall-clock read failed. | **Fixed.** Only a missing monotonic time (0) drops a reading. A missing wall time prints `none`, never 0. Tested in the analysis tests and in `test_advice_wall_time_missing`. |
| T1 | — | No test near an hour boundary. | Added with B1. |
| T2 | — | Untested: a saturated day meeting the target; slot reuse after 72 h; wrap of the 144-point history ring; equal timestamps. | **Added** tests for all four. |
| T3 | — | Hub: no test of advice with a failed clock, or of catch-up after a late `hub_timers`. | **Added** `test_advice_timing`. It also documents that advice rides on the heartbeat: a due time with no heartbeat goes out with the next heartbeat, at most 10 s later. |
| T4 | — | `test_advice_lines_ignored` uses a hand-copied advice line, and only the report path. | **Recorded, not changed.** Linking the hub into the soak report test would widen this change. The copy was updated to the final format, including the `clock_unavailable` form. The recorder counts events by name and was not changed. |
| D1–D5 | — | "Rolling 24 h" wording; "larger than" vs ≥ for the trend bound; the false overflow comment; `*_clock_untrusted` printing 0 for a sensor never seen; the restart sentence. | **Fixed:** "last 24 complete hours"; "at least"; the comment corrected; `*_clock_untrusted=none` until a valid reading arrives; the restart sentence rewritten. |
| N1 | nit | Missing function comments on `main` (`src/main.c`, `tests/test_analysis.c`), and a misplaced `main` comment in `tests/test_soak_report.c`. | **Fixed.** |
| N2 | nit | The analysis test output had no SIMULATED label. | **Fixed.** |
| N3 | nit | `PLANT_LIGHT_SATURATED_MLX` duplicated a wire constant with nothing tying them together. | **Fixed** with B2. |
| N4 | nit (unverified) | The 75-count trend bound was worked out for 5-reading medians, but history points could come from 3-reading medians. | **Fixed.** Trend points are saved, and trends computed, only from full 5-reading medians. Tested: a 3-reading median gives no trend and saves no point. |
| N5 | nit | `plant-monitor --simulate` would print `soil_median_counts=0` with no median. | **Fixed** (prints `none`). |

## Checked by the reviewer and found intact

- **Hub timing:** `hub_wait_ns` and heartbeat timing are unchanged. Advice only rides on a heartbeat that is already due.
- **Failure paths:** on storage failure, `hub_timers` returns early as before. The close advice comes after `final_counts`, and its status is merged with `worse()`. Advice is `important=0`, so a text-log failure behaves as before.
- **Labels and size:** the label comes from `line_start`. The worst-case advice line is about 1,125 bytes, under `ADVICE_CAP` (2048) and the recorder's 2048-byte line limit.
- **Soak tools:** the notes contain no `=` or `"`, so `soak_kv_find` cannot read note text as a field. `report.c` ignores the event, and `event_tail` counts it.
- **`CLAUDE.md`:**
  - C17 with `-Werror -pedantic` builds clean, with no VLAs;
  - no I/O or heap in the analysis, and integer arithmetic only;
  - units in names;
  - simulated data labelled;
  - only measured references used, and no dry point or light target invented.

## After the fixes

- **Mutation check** (on the Pi): 46 planted bugs in the analysis and the hub integration, including 9 for the fixes above, and all 46 are caught.
  - The first pass caught 45. The survivor (a missing wall time printed as 0) led to `test_advice_wall_time_missing`.
  - An earlier, pre-review run reported misleading results for its hub mutants, because restored files kept old timestamps and `make` did not rebuild. Every later run deletes the test binaries before each build.
- **Results:** see `docs/reviews/M4-plant-analysis-pi-results.md`.
