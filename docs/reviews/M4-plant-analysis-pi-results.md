# M4 plant analysis: Raspberry Pi results

| Item | Value |
|---|---|
| Date | 2026-12-03 (UTC; Pi clock `NTPSynchronized=yes`, checked at 18:07:33 UTC, right after the live run) |
| Who | Claude Code over SSH, at Michael's request. Nobody was at the Pi during the live run. |
| Tree | `michael/plant-analysis`. The checks and the live run used the working tree that became commit `9f00e62` (tar of tracked and new files without `transcripts/`; SHA-256 starts `455567c316f40fad`, the same before the commit). This file and the agent review are added after it. |
| Machine | Raspberry Pi 3 Model B+, `Linux 6.18.50-plantmonitor-va48 aarch64`, gcc 14.2.0 (Debian 14.2.0-19), valgrind 3.24.0 |
| Hardware | Bus 1; BH1750 `0x23`; soil sensor `0x36`. No `sudo` was used. |
| Raw evidence | Kept on the Pi only, in the folders named below. Not in this repository. |

User names, the hostname and network details are left out on purpose.

## Build and test checks (final tree)

Folder: `~/plant-monitor-check.analysis3-mvs4WY`, new, made with `mktemp -d`.

| Check | Result |
|---|---|
| `make` | exit 0 (13 s) |
| `make test` | exit 0 (46 s); all 24 suites passed, including the rewritten `test_analysis`, `test_hub` with 5 new advice tests, and `test_soak_report` with `test_advice_lines_ignored` |
| `make asan` | exit 0 (138 s); the same 24 suites under AddressSanitizer and UndefinedBehaviorSanitizer, with no sanitizer reports |
| `make memcheck` | exit 0 (109 s); 46 valgrind summaries, all `0 errors` |

**Earlier runs on the way:**
- `~/plant-monitor-check.analysis1-LjyEd0`, first tree: `make test` failed in a new hub test that expected the wrong light note (`INSUFFICIENT_DATA` gives the coverage note, not the "no target" note). The test was corrected, not the code.
- `~/plant-monitor-check.analysis2-U3M9EZ`, after the review fixes: all four checks passed. `tests/test_hub.c` then gained `test_advice_wall_time_missing` (from the mutation check), so the final run above was repeated from the start in a new folder.

## Mutation check

**Folders:** the final run is in `~/plant-monitor-mutants.analysis3-jZMJCX`; the pre-review run is in `~/plant-monitor-mutants.analysis2-1UGTaw`.

**Method:**
- One planted bug at a time, in `src/analysis/plant_analysis.c` or `src/hub/hub.c`.
- The test binaries are deleted before each build.
- A mutant is caught if `test_analysis` or `test_hub` fails.
- The unmutated tree passed before and after.

| Run | Mutants | Caught |
|---|---|---|
| Before the review | 37 | 37, after four new tests (see below) |
| After the review fixes | 46 (the 37 plus 9 for the fixes) | 45, then 46 after `test_advice_wall_time_missing` |

The first pre-review pass left four survivors. Each one showed a missing test, and each test was added:
1. An invalid light reading covering time.
2. The "dry threshold set" flag being ignored.
3. The oldest history point being used instead of the newest.
4. `>` instead of `>=` at exactly the light target.

A run before those, in `~/plant-monitor-mutants.analysis-1RxTQ7`, is **not counted**. Restored files kept their old timestamps, so `make` reused stale binaries, and its results for the hub mutants were wrong.

## Live run: the hub's advice with both real sensors

**Setup:**
- **Processes:** `plant-hub --data-dir data`, plus `plant-capture --sensor light` and `--sensor soil` on bus 1 with `--hub-socket`, at the default proposed rates (light every 10 s, soil every 60 s), on the final build.
- **Time:** 18:02:55 to 18:06:16 UTC, with 200 s of capture, then SIGTERM.
- **Probe:** left in the soil where Michael put it back at 17:04 UTC. The light and the probe were not observed.

| Check | Result |
|---|---|
| scan | only `0x23` and `0x36` |
| exits | light 0, soil 0, hub 0; empty stderr everywhere; no `plant-` process left |
| storage | `storage-dump` `PASS`: 26 records (START, 21 light, 4 soil), all valid, `simulated_records=0`, 0 bad, 0 sequence breaks |
| labels | all 72 hub log lines `LIVE` |
| advice lines | 5: with the first heartbeat, at about 60, 120 and 180 s, and at close |

**The advice lines, shortened** (every line also has `uncalibrated=light_target,soil_dry_threshold`, `soil_air_ref_counts=322 soil_moist_ref_counts=850` and the three notes):

| When | advice | light | light this hour (mlx-h) | soil | soil median (n) |
|---|---|---|---|---|---|
| start | `NO_DATA` | `UNAVAILABLE` (`NEVER_SEEN`) | 0 | `UNAVAILABLE` (`NEVER_SEEN`) | none (0) |
| +60 s | `COLLECTING` | `INSUFFICIENT_DATA` | 7179 | `COLLECTING` | none (1) |
| +120 s | `COLLECTING` | `INSUFFICIENT_DATA` | 15723 | `COLLECTING` | none (2) |
| +180 s | `COLLECTING` | `INSUFFICIENT_DATA` | 24211 | `AT_MOIST_REF` | 825 (3) |
| close (+200 s) | `COLLECTING` | `INSUFFICIENT_DATA` | 28454 | `AT_MOIST_REF` | 850 (4) |

**Notes on the line at close:**
- `light_note="Light readings cover under 80% of the last 24 complete hours, so light is not judged yet."`
- `soil_note="Soil is at the moist reference, so no water is needed now. This is not a sign of overwatering."`

**The stored values** match the medians:
- Soil: 825, 820, 875 and 877 raw counts. The median of the first three is 825; of all four, (825 + 875) / 2 = 850.
- Light: 504.2–520.8 lx.
- `light_mlx_hours_24h` is 0, because no complete hour has passed. The light so far is in `light_mlx_hours_this_hour`.

**What this shows:**
- **Both sensors feed one analysis.** Each advice line shows both sensors' states together.
- **Advice follows the readings:**
  - `NO_DATA` before any reading;
  - soil `COLLECTING` until 3 readings arrive, then `AT_MOIST_REF`;
  - light `INSUFFICIENT_DATA`, because judging light needs 80% of 24 complete hours.
- **Nothing is invented.**
  - There is no `WATER` advice and no `DRY` state, because no dry threshold is set.
  - Light is not judged.
  - Every line names what is not calibrated.

**What it does not show:**
- **The probe-out case live:** `CHECK_SOIL_PROBE` was not tested with the real sensor. It needs someone at the Pi to lift the probe. It is covered by SIMULATED tests only.
- **A trend, or a light verdict:** these need at least 1 hour and about 20 hours of running.
- **The partial-sensor cases live:** `SOIL_ONLY` and `LIGHT_ONLY` were not run with a sensor unplugged. They are covered by SIMULATED tests only.

**Observation, cause unknown:** light read 504–521 lx here, against about 332–348 lx this morning (`docs/reviews/M4-sensor-calibration-results.md`, tests 1 and 2) and about 536 lx right after the probe was reinserted. It is still not known whether the BH1750 was moved or the lighting changed.
