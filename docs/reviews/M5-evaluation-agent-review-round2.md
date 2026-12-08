# M5: fresh-context agent review of the evaluation, round 2 (PR #42)

Reviewed: commit `1911d41` (`EVALUATION.md`, `tools/eval/**`) against its
parent `e33ea61`. Date: 2026-12-08. Reviewer: a fresh-context Claude Code
subagent (general-purpose). It was given the diff, `CLAUDE.md`, the round 1
review ([`M5-evaluation-agent-review.md`](M5-evaluation-agent-review.md),
which also summarizes Jesse's review) and the raw-evidence locations. It was
read-only: it edited nothing in the repo, did not post to GitHub and did not
use the Pi.

This review does not replace Michael's or Jesse's review (`CLAUDE.md`).

**Overall:** no blockers. Every new or changed number in `EVALUATION.md`
matches the raw evidence, the committed report or the agent's own
recomputation. All 7 should-fix items of round 1 and all of Jesse's items
are fixed, and every round 1 nit but one. The agent found 2 new should-fix
items and 5 nits, below. The commit that adds this file addresses them
("Fixed in this commit").

## Inputs and checksums

Tools: macOS BSD awk ("version 20200816"); scripts run with `sh`.

- Bundle tarball `.sha256`: OK (`eafbd94d…2063d0`); `BUNDLE-SHA256SUMS`:
  45 OK, 0 failures.
- Loaded test `MANIFEST.sha256`: 21/21 OK; `diff -r` against the bundle's
  copy: identical.
- Soak manifest, with the README's path rewrite: 10/10 OK.
- The bundle holds the soak's `recorder.log` and manifest, the whole
  loaded-test folder and the reboot and Wi-Fi folders, and no soak hub,
  capture or storage logs, as `EVALUATION.md` says.

## Reproduced

- **Every README command** gives the published values exactly:
  `capture-timing.sh` (6 wake-up and 4 spacing rows), `cpu-window.sh` (soak
  and loaded), `flush-timing.sh` (soak `n=3017 … max=120192181`; loaded
  `n=129 p50=13647019 max=35673848`) and `latency-window.sh` (loaded window
  `n=177 … p50_ns=28843070817 p95_ns=58838964110 max_ns=58843059263`; soil
  n=29, p50 59.013 s).
- **`latency-window.sh` without a window** equals `plant-soak-report` in
  every field for both runs (soak light `18108 / 2176284780 / 29016021087 /
  58841463930 / 59015758150`, loaded light `776 / 7495325 / 28861324514 /
  58839541988 / 59014469761`, and soil).
- **Figure:** `rss-plot.sh … | cmp - docs/evaluation/soak-rss.svg`:
  identical.
- **Daily light, recomputed independently** from `light.log` by
  re-implementing the analysis's light sum (monotonic hour slots, periods of
  hours 1–24 and 25–48): `3100648` mlx·h at 96 % and `4666877` at 99 %,
  exactly the hub's advice lines; ratio 1.505; 0 saturated. The boundaries
  fall at about 16:45 CST.
- **181.2 ms:** median heartbeat to `sample` 181,190,514 ns (n=17,280).
  Tick 16640: 385,510,404 ns, wake-up 107 µs. Same-session idle maximum
  927,359,901 ns.
- **Duplicates:** both reports show `matched` = `stored` = `sample_lines`,
  `mismatched=0`, `stored_without_sample=0`, `sample_seq_gaps=0`.
- **Build:** `git diff c8bb869 v0.1.0 -- src include Makefile` is empty;
  `v0.1.0..1911d41` changes nothing in `src`, `include`, `Makefile` or
  `deploy`.
- **Citations:** the Pi test 4 criterion change (`fe9b44c`, 2026-12-04,
  `deploy/systemd/README.md`) and the storage-recovery build and restart
  times (`M4-storage-recovery-hardware-results.md`) match; every link in
  `EVALUATION.md` resolves.

## Findings

**Blocker:** none.

**Should fix**

1. **The duplicated-readings paragraph cites the wrong field.**
   `duplicate_samples` is not a count of duplicated readings: it counts
   recorder samples that saw two processes of one role that could write the
   same log (`src/soak/recorder.c:578-581`,
   `include/soak/event_tail.h:94-96`). The conclusion holds, but from the
   join: the report counts a second stored record with the same time as
   `stored_without_sample`, and `matched` = `stored` = `sample_lines`,
   `stored_without_sample=0` and `sample_seq_gaps=0` rule duplicates out.
   - **Fixed in this commit:** the paragraph rests on the join and sequence
     counts and says what `duplicate_samples=0` checks. Michael's session confirmed
     the field's meaning in `recorder.c` and the join in `report.c`.
2. **`latency-window.sh` joins wrongly without a warning.** The header said
   "capture restarts are handled", which holds only when no reading was
   dropped. With small synthetic logs:
   - a dropped reading, then a capture restart: a latency of 149 s (not
     possible with a 59 s timer), and the real reading counted as
     `not_accepted`; exit 0, label LIVE;
   - a hub restart that loses a batch and reuses a sequence number: 69 s,
     with `no_sync=0`.

   The published numbers are not affected (0 drops, 0 lost, output equal to
   the report).
   - **Fixed in this commit:** a latency over 60 s (the 59 s timer plus
     1 s) is left out and counted as `implausible_over_60s`; the summary
     line also counts `hub_starts` and `capture_hub_drops`; the header says
     the join is exact only with one hub start and no drops, and that a
     wrong match under 60 s cannot be detected. Both synthetic cases now
     report their wrong matches as implausible. Both runs show
     `implausible_over_60s=0 hub_starts=1 capture_hub_drops=0` and the same
     values as before.

**Nits** (all fixed in this commit)

- **README commands broke when pasted in order:** `cd $SO` and `cd $LT`
  changed the folder, and `$SO`/`$LT` were used before they were set. The
  checks now run in subshells after the variables are set.
- **The build sentence's source covered only the reboot and Wi-Fi tests.**
  It now also cites `M4-48h-soak-pi-results.md` (not rebuilt during the
  soak) and says that the loaded test's binaries are inferred: its precheck
  checked a clean `v0.1.0` checkout and executable programs, not their
  dates.
- **The README did not say which commands need files outside the bundle.**
  It now says the soak's `capture-timing.sh`, `flush-timing.sh` and daily
  light lines need the soak's hub and capture logs.
- **A `capture-timing.sh` comment overstated "whole log":** a heartbeat
  with a schedule but no clock is counted only inside the window. Comment
  corrected.
- **"51 % more light" compared days of different coverage** (96 % and
  99 %). The sentence now says so.

## Still open from earlier reviews

Not changed in this commit, left for a follow-up:

- `capture-timing.sh`'s `==` header lines still carry no data label.
- `cpu-window.sh` has the malformed-line problem that `capture-timing.sh`
  no longer has: without `mono_ns` on the hub's last loaded proc line it
  printed `elapsed_s=-254980 … cpu_pct=none` and exited 0; a missing `fds`
  counts as 0; a missing input exits 2 with only awk's error. Its
  `UNLABELED` and PID-only keys (Jesse's nits) are also open.
- `rss-plot.sh` checks the supervisor's minimum and maximum, not that its
  step falls at the restart.
- The raw-log archive decision.

## Not verified by the agent

- **mawk and the Pi build:** the Mac has no mawk, and the agent had no Pi
  access. Michael's session ran the scripts with the Pi's mawk on a copy of the bundle
  for `1911d41`, and `make` and `make test` exited 0 there; the agent did
  not see that output.
- The binaries' dates on the Pi at the time of the loaded test.
- Pi tests 2–4, storage recovery and the socket-buffer numbers against raw
  data (checked against the committed results files only; unchanged rows).
