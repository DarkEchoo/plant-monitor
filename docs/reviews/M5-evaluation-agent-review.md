# M5: fresh-context agent review of the evaluation (PR #42)

Reviewed: commit `c4c66c6` (`EVALUATION.md`, `README.md`,
`docs/evaluation/soak-rss.svg`, `tools/eval/**`) against its parent.
Date: 2026-12-07, evening. Reviewer: a fresh-context Claude Code subagent
(general-purpose). It was given only the diff, `CLAUDE.md`,
`docs/design.md`, the cited results files and the raw-evidence locations.
It was not shown Jesse's review of #42. It was read-only: it edited
nothing in the repo, did not post to GitHub, and did not use the Pi.

This review does not replace Michael's or Jesse's review (`CLAUDE.md`).

**Overall:** no blockers. Every number in `EVALUATION.md` that the agent
checked matches the raw evidence or a committed results file. The three
analysis scripts reproduce their published outputs exactly, and
`rss-plot.sh` reproduces the committed figure byte for byte. The build
claim holds. The agent raised 7 should-fix items and 8 nits, below.

**What the agent could already see:** the review ran after the M5
evaluation evidence bundle was made, and after
`M4-systemd-reboot-wifi-pi-results.md` was written but before it was
committed. The agent noticed both. It used the bundle as raw evidence,
and finding 4 below refers to the then-untracked file.

## Inputs and checksums

Tools: macOS BSD awk ("version 20200816"); scripts run with `sh`.

- **Evidence bundle** (not in git; see "Raw evidence" below):
  - the tarball's `.sha256` gave OK;
  - `BUNDLE-SHA256SUMS` gave 45 OK and 0 failures.
- **Soak** (Mac copy of `soak-20261204-173359`):
  - The manifest lists absolute Pi paths, so the agent hashed all 10
    files by hand. All 10 match, including `recorder.log` `71d82fba…6909`.
  - The committed `M4-48h-soak-evidence/` manifest and report are
    identical to the evidence copies.
- **Loaded test** (`loadtest-20261207-143459`):
  - `MANIFEST.sha256` 21/21 OK;
  - `diff -r` against the bundle copy: identical.
- **Reboot and Wi-Fi:**
  - `SHA256SUMS` 8/8 OK;
  - `manifest-20261204-162013.txt` 8/8 OK;
  - the NOTE.txt hash matches.

## Reproduced

- **Build claim:** `git diff v0.1.0 c4c66c6 --stat -- src include Makefile deploy`
  is empty.
- **`capture-timing.sh`, every wake-up row:**
  - soak light `n=17280 min_ns=64082 p50_ns=99573 p95_ns=127886 p99_ns=137014 max_ns=247639`;
  - soak soil `50192/92284/104205/111059/212524`;
  - loaded light `n=178 … 78416/82030/295635/2474152/2475278`;
  - loaded soil `n=177 … 78728/82332/87523/2474261/2477059`;
  - same-session idle light `n=580 … 80435/106959/117131/137617/354939`, and soil;
  - `max_missed_ticks=0` everywhere.
- **Spacing rows** all match, for example soak light `n=17279`, min
  9,795,769,903 ns and max 10,204,639,141 ns. The tail counts under load
  give 12 of 355.
- **`cpu-window.sh`:**
  - soak hub 9,830 ms (0.0057 %), light 10,180, soil 3,290, supervisor
    7,540 ms;
  - loaded hub 50 / light 70 / soil 30 / supervisor 20 ms over 1,680 s;
  - the RSS and FD values match.
- **RSS over the soak:** the supervisor (1456 → 1460 kB at the restart
  sample) is the only value that changes, and the FDs never change.
- **`flush-timing.sh`:**
  - soak `n=3017 p50=12073088 p95=18134275 p99=33512569 max=120192181 negative=0`;
  - loaded `n=129 p50=13647019 max=35673848`;
  - the method is checked against `src/hub/hub.c`.
- **Figure:** `rss-plot.sh … | cmp - docs/evaluation/soak-rss.svg`: identical.
- **Section 3:** planned, attempts, stored, lost, gaps, latency and
  cross-check, for both runs, match `plant-soak-report`.
- **Section 5:** 3,019 `store_sync` lines (3,017 age, 1 start, 1 close),
  21,127 records, a median of 7 per sync.
- **Section 6:** advice counts 1 / 1,152 / 1,866;
  `light_mlx_hours_24h=5694097`.
- **Loaded window:**
  - NOTE.txt's reconstructed `LOAD_TO` is consistent with the logs;
  - vmstat has 178 rows with 0 % idle;
  - thermal min/median/max 53.7/70.9/73.6 °C;
  - 171 of 176 samples show `0x80008`, first at 14:37:16;
  - 1.4 GHz throughout.
- **Fault, Pi tests 2–4, storage recovery, socket numbers, reboot and
  Wi-Fi:** match the fault note, `M4-systemd-service-pi-results.md`,
  `M4-storage-recovery-hardware-results.md`, `docs/design.md` and the
  bundle's raw logs.

## Findings

**Blocker:** none.

**Should fix**

1. **`tools/eval/flush-timing.sh` reports success on missing input.**
   Michael checked this: `sh tools/eval/flush-timing.sh /nonexistent/hub.log`
   prints `awk: can't open file /nonexistent/hub.log n=0` and exits 0.
   - The pipeline has no pipefail, and the label is read from the first
     awk's stderr file, so the error text becomes the label.
   - The temp file `${TMPDIR:-/tmp}/flush-timing.$$` is predictable and
     has no `trap`.
   - With `n=0`, the `batches_without_accept_line` line is never printed.
2. **`tools/eval/capture-timing.sh` (lines 65–71 and 91) turns malformed
   lines into LIVE data.**
   - A heartbeat without `scheduled_mono_ns` counts as scheduled at 0. A
     test line gave `LIVE n=1 min_ns=12000000000`, a 12 s "wake-up
     delay".
   - A sample without `mono_ns` gives a negative spacing.
   - Require numeric fields and count the rejected lines.
3. **`tools/eval/rss-plot.sh` hard-codes text that looks computed.**
   - Fixed text: the `<desc>`, the end labels and the title (lines 42 and
     77–79). Fixed axes: XMAX=51, YMIN/YMAX 1400/1560 (lines 19–20).
   - Test: with the hub's RSS changed to 1900 in a scratch copy, the
     script exited 0, still printed "hub 1,484 kB", and drew the line off
     the canvas.
   - With no restart, a "light kill -9" line is drawn at hour 0 (lines 31
     and 69).
4. **The evidence locations in `EVALUATION.md` are out of date.**
   - Line 139 says the reboot and Wi-Fi evidence is "Pi only".
   - Line 166 says those tests "have no results file in `docs/reviews/`"
     and that their raw evidence is only on the Pi.
   - Both need updating once `M4-systemd-reboot-wifi-pi-results.md` is
     committed and the bundle is shared.
   - Also add one line saying the running binaries were built from
     `c8bb869`, whose sources equal `v0.1.0`.
5. **`EVALUATION.md:136` says "Criterion failed" for `kill -9` of the
   supervisor** without saying that both partners changed the criterion
   on 2026-12-04 (`deploy/systemd/README.md:125-148`: a clean hub exit is
   not required; `KillMode=mixed` kept). Michael checked this. Row 135
   mentions its criterion change, so the two rows read inconsistently.
6. **`EVALUATION.md:119-122` calls whole-run latency "the loaded test".**
   - The p50 28.9 s, p95 58.8 s and max 59.0 s cover the whole 2.1 h
     run. Only 177 of its 776 light records fall inside the load window.
   - Inside [LOAD_FROM, LOAD_TO] the agent gets `n=177 p50=28843070817
     p95=58838964110 max=58843059263`.
   - The conclusion holds, but the text should state the window or use
     these numbers.
7. **Two items of `docs/design.md`'s evaluation plan are not covered.**
   - "Consistency of daily light measurements …" (`design.md:397`) is
     neither reported nor listed under Limitations. The soak has
     `light_days_judged=2`.
   - "Missing **or duplicated** readings" (`design.md:393`): duplicates
     are never mentioned, although the report has `duplicate_samples=0`,
     `mismatched=0` and `stored_without_sample=0`.

**Nits**

- **`EVALUATION.md` lines 137–138 and 154:** these rows come from
  `M4-storage-recovery-hardware-results.md`, run on `3fb5df4` plus an
  uncommitted diff, not on the `v0.1.0` build that the header implies.
  Say so.
- **`EVALUATION.md:12` says "one per core",** but `b4-load.sh` does not
  pin the processes (no `taskset`). Only vmstat's 0 % idle shows that all
  four cores were busy.
- **`EVALUATION.md:72` mixes two baselines:** 385.5 ms is measured from
  the heartbeat, while 181.3 ms is from the scheduled tick. From the
  heartbeat, the usual reading takes 181.2 ms.
- **`EVALUATION.md` lines 31 and 59 say spacing is between "stored
  readings",** but the script measures capture `sample` lines. They are
  equal here only because nothing was lost.
- **`EVALUATION.md:173` cites `M4-sensor-calibration-results.md`** for
  "classification accuracy and plant-moving tests were not run", but
  that file never mentions either test.
- **`tools/eval/README.md:22-24` says `shasum -a 256 -c`** for the soak
  manifest. That fails on the Mac copy because the paths are absolute Pi
  paths. Say how to check it.
- **`rss-plot.sh`:**
  - its awk functions `px`, `py` and `addpt` have no comments;
  - `v[]` is not cleared between lines, so a missing field reuses the
    previous line's value.
- **`capture-timing.sh` lines 52 and 81:** the `==` header lines carry no
  data label.

## Not verified

- Running the scripts with mawk on the Pi: all results reproduced with BSD
  awk on the Mac, but mawk may print large integers differently.
- That the soak and the loaded test ran byte-identical binaries: no hashes
  of the binaries were recorded.
- Pi tests 2–4, storage recovery and the socket-buffer numbers against raw
  data: their raw evidence is not in the bundle, so these were checked
  against the committed results files and `docs/design.md` only.
- That the capture's heartbeat `mono_ns` is read before any sensor work
  (`capture_log.c` was not fully traced).

## Overlap with Jesse's review

Jesse's review raised these same items:

- should-fix 3 (`rss-plot.sh` hard-coded values) and 7 (the plan items);
- finding 4's missing results file;
- the nits on `v[]`, the spacing definition, the `/tmp` file and
  181.2 ms.

The agent found these, which Jesse did not:

- the missing-input exit status in `flush-timing.sh` (1);
- malformed lines in `capture-timing.sh` (2);
- the criterion wording in row 136 (5);
- the loaded-latency window (6);
- the nits on the test build, `taskset`, the calibration citation and
  the manifest check.

## Raw evidence

The raw logs are not in git. A read-only copy of what this review used is
in Michael's M5 evaluation evidence bundle,
`M5-evaluation-evidence-20261207.tar.gz`, shared separately with its
SHA-256:

- the soak's `recorder.log` and manifest;
- the loaded-test folder;
- the reboot and Wi-Fi evidence.

The archive decision is still open.
