# M5 provisional soil moisture estimate: fresh-context agent review

**What was reviewed:** the working tree of `michael/soil-moisture-estimate` before its first commit, against `main` at `d91037f`:
- the analysis module (`src/analysis/plant_analysis.c`, `include/analysis/plant_analysis.h`);
- the hub's advice line (`src/hub/hub.c`, `log_advice`);
- the tests (`tests/test_analysis.c`, `tests/test_hub.c`);
- `docs/design.md`, "Analysis as built".

**The change:** a provisional moisture estimate from the existing 5-reading soil median: `round((median − 300) × 100 / 700)`, clamped to 0–100, plus a descriptive band (under 400 `VERY_DRY`, 400–599 `NEEDS_WATER`, 600–749 `GETTING_DRY`, 750–849 `HEALTHY_DAMP`, 850–949 `MOIST`, 950 and up `VERY_WET`). The ends, 300 and 1000, and the bands were chosen by the team on 2026-12-08 without a dry-soil measurement. **They are not a calibration.** The estimate is reported only: it must not change the soil state, the dry threshold, the advice code or `uncalibrated=`. On purpose, it does not use `soil_relative_moisture_pct`, which PR #41 reserves for measured references.

**Reviewer:** a general-purpose agent with no conversation context, on 2026-12-08. Read-only: it changed no files and touched no git state.
- **Asked to read first:** `CLAUDE.md`, `docs/design.md` ("Analysis plan") and `docs/reviews/M4-sensor-calibration-results.md`.
- **Also read:** PR #41's `parse.js` and `plant_monitor_view.py` (branch `cockpit-dashboard`), and the advice-line readers in `src/soak` and `tools/`.
- **What it ran on the Mac:**
  - `test_analysis`, built fresh with `-std=c17 -Wall -Wextra -Werror -pedantic -Wvla`;
  - a scratch copy of `test_hub` without its two `/dev/full` tests;
  - a worst-case advice line built for length.

**Verdict:** no finding changes existing advice. The advice code still comes only from `plant_analysis_combine(light, soil, trend, soil_dry_threshold_set)`. The estimate is written only into new result fields, and `uncalibrated_list` and `soil_state` are untouched. Every old field on the advice line keeps its text and order.

This review does not replace Michael's or Jesse's review.

## Findings and what was done

| ID | Severity | Finding | Resolution |
|---|---|---|---|
| S1 | should-fix | The `NEEDS_WATER` note, "Estimate: needs water.", appears on the same line as `soil_note`'s "…there is no watering advice." A reader would take it as a watering instruction, which `design.md` says the band is not. `VERY_DRY` could carry the same caveat. | **Fixed.** Both notes now say "(provisional, not a watering instruction)". `test_notes` checks both. |
| S2 | should-fix | The "changes no decision" checks in `test_moisture_estimate` (`soil != DRY`, `advice != WATER`) could not fail: with no dry threshold, DRY and WATER cannot happen at all. Suggested: compare runs with the default estimate ends against very different ones, with a dry threshold set. | **Fixed.** New `test_estimate_changes_no_advice` runs 21 soil levels (0 to 4095) with both estimate settings (300/1000 provisional vs 0/4095 marked measured), with and without a SIMULATED dry threshold of 600. Each run uses full 5-reading medians 1 h apart and a full day of light. Soil state, trend, light verdict, advice, median and settings must be equal. The test asserts that it reached `WATER` and `DRYING`, and that there is no `WATER` without a dry threshold. |
| S3 | should-fix | The band bounds are fixed macros (400…950), but the percentage follows the configurable ends. After calibration the two can disagree: with ends 450/880, a median of 430 gives 0% but `NEEDS_WATER`. | **Documented, not changed.** The header and `design.md` say the bands are fixed raw counts that do not move with the ends, and must be reviewed when soil is measured. Deriving the bands from the ends would change the agreed ranges. |
| N1 | nit (depends on configuration) | Once a dry threshold is set, the line can contradict itself: a threshold of 780 and a median of 760 give `advice=WATER soil=DRY` next to `soil_moisture_band=HEALTHY_DAMP`. | **Documented.** `design.md`: the threshold alone decides `DRY` and `WATER`, and the descriptive band can disagree with it. No dry threshold is set today. |
| N2 | nit | The `default_config` comment, "chosen … from the readings seen so far", gives the values a source the brief did not give. | **Fixed.** It now says they were chosen by the team as reference values, not measured dry or wet points. |
| N3 | nit | `design.md` says "added December 8" with no year. | **Fixed:** 2026-12-08. |
| N4 | nit | With no median the band prints `none` (lowercase) while the enum name is `NONE`; this matches the existing `none` convention. Nothing asserts the longest advice line stays under PR #41's 1,600-character parse cut; the margin is about 146 characters. | **Recorded, not changed.** The 1,600 limit belongs to PR #41's exporter, which is not merged, so a hub test would depend on another PR. The margin is passed on to Jesse. |
| P1 | possible, not verified | Air reads about 322 counts, so a probe in air shows about 3%. Harmless, but worth a line so nobody reads 3% as "some moisture". | **Documented** in `design.md`: 0% is a chosen end, not "no water". |

## Checked by the reviewer and found intact

- **Arithmetic:**
  - The reviewer checked rounding and clamping by hand (399→14, 850→79, 950→93; 301 on a 300–500 span →1).
  - The arithmetic is 64-bit, and `median − dry` runs only after the `median <= dry` return.
  - The band edges match the agreed ranges.
- **Paths without an estimate:** the estimate is set only where a median exists, so the stale and collecting paths print `none` with an empty note. Both are tested.
- **Settings check:** the new `wet <= dry` refusal in `config_ok` cannot reject an existing caller. `hub.c`, `main.c` and every test start from `plant_analysis_default_config` or NULL.
- **Line length:** the worst case is 1,454 characters (SIMULATED label, every number at its maximum, the longest notes, `mono_errno`). That is under the limits for:
  - `ADVICE_CAP` (2048);
  - the soak tail's 2047;
  - PR #41's exporter parse cut of 1,600.
- **Parsing:**
  - The new notes contain no `=` or `"`.
  - The new keys match the exporter's `([A-Za-z0-9_.]+)=(?:"([^"]*)"|(\S*))`.
  - `relativeMoisture()` in PR #41 reads only `soil_relative_moisture_pct`, so the page ignores the new fields until Jesse adds them.
  - `src/soak` parses counter events only, `tools/eval` greps `mono_ns`, and nothing depends on field position.
- **`CLAUDE.md`:**
  - no VLAs;
  - every new function has a comment;
  - units are in the names (`_counts`, `_pct`);
  - the SIMULATED test settings are labelled.

## After the fixes (Mac only)

- **Results:**
  - `test_analysis` passes, also under ASan and UBSan with `-Wvla`.
  - The scratch `test_hub` (without the two `/dev/full` tests) passes under ASan and UBSan.
  - `test_soak_report` and `test_soak_parse` pass.
- **Mutation check:** one planted bug, in a scratch copy: a low estimate (under 20%) set the soil state to `DRY` when a dry threshold was set.
  - With only `test_estimate_changes_no_advice` in `main`, the test failed with `res.soil == base.soil`.
  - With the real code, it passes.
- **macOS limits:** the full suite cannot run on the Mac: macOS has no `/dev/full` or `linux/i2c-dev.h`, and unmodified `main` fails the two `/dev/full` hub tests the same way there.

## Raspberry Pi results (2026-12-08)

The full suite ran on the Pi (`Linux 6.18.50-plantmonitor-va48 aarch64`). It used a copy of the working tree in a new temporary folder under `~`, at `nice -n 19`, and the folder was deleted afterwards. It did not touch `~/plant-monitor`, any service, the sensors, or PR #41's exporter (still active with 0 restarts, its snapshot still updating).

| Step | Exit | Finished |
|---|---|---|
| `make` | 0 | 20:40:32 |
| `make test` | 0 | 20:42:18 |
| `make asan` | 0 | 20:46:41 |
| `make memcheck` | 0 | 20:50:19 |

- **Analysis and hub tests:** `test_analysis` and `test_hub` pass in `make test`, `make asan` and `make memcheck`. On the Pi this includes the two `/dev/full` hub tests and the advice-line assertions.
- **ASan:** no `ERROR` report. It printed "reaped 3 LeakSanitizer tracer stray(s)", which is the known test-only message, not a sanitizer report.
- **Valgrind:** 110 `ERROR SUMMARY` lines, all with 0 errors.
  - `test_start_retry` (supervisor, not changed here) logs its existing SKIPPED line under Valgrind, which cannot continue after a failed `execve` (`errno 26`, ETXTBSY).
