# M5: soil band and dashboard on the Pi (hardware verification, 2026-12-09)

Michael ran the "Path for this Pi" steps in `deploy/cockpit/README.md` on the
team's Raspberry Pi 3 B+ (custom kernel `6.18.50-plantmonitor-va48`, both live
sensors) on 2026-12-09, from 18:31 to 18:42 CST.

**What this is.** A short hardware check of the deployed build. It shows that the
updated checkout builds and passes its tests on the Pi, that the hub reopens the
existing storage log cleanly, and that both sensors, the soil band and the
dashboard work.

**What it is not.** It is **not** part of the evaluation, and it adds no number
to `EVALUATION.md`.
- `EVALUATION.md` and the 48-hour soak describe tag `v0.1.0`. The soak ran on
  2026-12-04 to 12-06. Its evidence is the checksummed copy in
  `docs/reviews/M4-48h-soak-evidence/` and the raw-log bundle described in
  `tools/eval/README.md`.
- This check ran `main` at `cab73f6` for about 5½ minutes (supervisor start to exit, 328.6 s on the monotonic clock; stopped at 18:41:59 CST).
- Since the soak, `/var/lib/plant-monitor` on the Pi has had more readings added:
  - the later `v0.1.0` run;
  - a `467b63f` run earlier on 2026-12-09;
  - this run.

  So it no longer matches the soak manifest. The soak evidence is the earlier copy.

## Version

| | |
|---|---|
| `STAMP` | `20261209-183143` |
| `~/plant-monitor` before | `467b63f` (updated from `v0.1.0` earlier on 2026-12-09) |
| `~/plant-monitor` after | `cab73f6` (#52 merge), `v0.1.0-73-gcab73f6`, fast-forward only |
| Product code changed `467b63f`→`cab73f6` | none (`git diff --stat 467b63f HEAD -- src include Makefile` printed nothing) |
| Page installed | #51's page, from `~/plant-monitor/interface/cockpit/plant-monitor/` |
| Exporter | unchanged: `~/plant-monitor-dashboard` (`5b56de5`), runtime-only unit |

## Saved output (on the Pi)

These files are in `/home/plantmonitor/` on the Pi and are not in git:

| File | sha256 |
|---|---|
| `pm-pr52-deploy-steps1-3.txt` | `e80aaae269a6f66a843f181b272c20b243a8b4692a88e4f4d49f0b0012744db0` |
| `pm-pr52-deploy-steps4-7.txt` | `c046106e264dc9897d8c5978283bfaed92109b675bfd7dc16844ce66a6c6a953` |
| `pm-pr52-snapshot-20261209-183143.json` | `94792ce87f540543d1e90efae8ee3a30eb094c5ac14c1b667932983949c2861d` |
| `pm-pr52-deploy.sh` (steps 1–3) | `98741e94b7c6f97ece012e58ae648b36dc035a95a5dd7f89a107282f71d4ccde` |
| `pm-pr52-sudo-steps.sh` (steps 4–7) | `8519549c7265ba07f45a9da10b37441bb77598517ae43571549a5ac93c6cc4af` |

`pm-pr52-make.log` and `pm-pr52-make-test.log` hold the build and test output.

A first attempt at steps 1–4 (`pm-pr52-deploy-steps1-4.txt`) stopped at step 2,
because `sudo` asked for a password. It changed nothing. The data files belong
to `plantmonitor`, so steps 1–3 were rerun without `sudo`. Steps 4–7 were run by
Michael in an interactive SSH session.

## Results

**Step 1, starting state:**
- the product was `inactive` and `disabled` at boot;
- the checkout was clean, at `467b63f`;
- the exporter unit was loaded and `active`.

**Step 2, data copy.** `/var/lib/plant-monitor` (29M) was copied to
`~/pm-backup-20261209-183143`, and `diff -r` printed `copy identical`. Nothing
was moved or deleted. The earlier copy `~/pm-backup-20261209-143944` is kept.

**Step 3, fast-forward and tests:**
- `make` and `make test` both exit 0. The log has 28 "tests passed" lines.
- `lint_readonly: OK (page and exporter are read-only)`.
- Python interface tests: `Ran 48 tests`, `OK`.
- The Pi has no Node.js, so `parse.test.mjs` was not run there.

**Step 4, page:** installed and compared file by file, with no `DIFF`. The 5 files
are `index.html manifest.json parse.js plant-monitor.css view.js`.

**Step 5, start by hand:**
```
enabled: disabled   (must be disabled)
active
active
new-recovery
result=OK
valid_records=21239
removed_bytes=0
```

**Step 6, the band** (the first advice line after the start that had a band):
```
LIVE
advice=COLLECTING
uncalibrated=light_target,soil_dry_threshold
light=INSUFFICIENT_DATA
soil=AT_MOIST_REF
soil_median_counts=886
soil_readings_used=3
soil_moisture_estimate_pct=84
soil_moisture_band=MOIST
soil_moisture_refs=provisional
```

`COLLECTING` is expected: the light history restarts with every hub start.
`WATER` could not appear, because the soil was moist (median 886, above 500).

**Latest sensor samples:**
- **Light:** `LIVE valid=1 value=715833 unit=millilux i2c=OK`.
- **Soil:** `LIVE valid=1 value=876 unit=raw_counts i2c=OK`.

**Freshness, as the script printed it:**
```
light: label=LIVE age=2.6s -> STALE
soil: label=LIVE age=2.8s -> CURRENT
advice: label=LIVE age=2.8s -> CURRENT
snapshot: age=0.3s -> CURRENT; contains soil_moisture_band: True
```

**The light `STALE` is an error in the verification script, not in the
monitor.**
- **The script's rule:** it imitates the page's rule, `CURRENT` when a reading's
  age is at most 2 × the sampling interval. But it was written with a 1 s light
  interval (`pm-pr52-sudo-steps.sh`, line 42), so any age over 2 s printed
  `STALE`.
- **The real interval** is 10 s:
  - `README.md`, "What it does";
  - the exporter's `--light-interval-s` default of 10, which the page uses
    through `intervals_ns`;
  - the Pi's own light log, whose consecutive samples are 10.0 s apart on the
    monotonic clock.
- **The correct result:** by the page's rule, a 2.6 s light reading is `CURRENT`
  (limit 20 s). Cockpit showed it as `CURRENT`.

**Cockpit** (Michael logged in as the viewer and reloaded the page). Observed:
- **The page:**
  - the read-only page and a `LIVE` snapshot that kept updating;
  - the product service active and running, disabled at boot, with 0 systemd
    restarts.
- **The processes:** supervisor, hub, light and soil all running, with no child
  restarts, hangs or degraded processes reported.
- **The readings:**
  - **Light:** 726.667 lux, "moderate", `LIVE`, valid, `CURRENT`.
  - **Soil:** 892 raw counts, `LIVE`, valid, `CURRENT`.
  - Neither sensor showed a failed reading during the run.
- **Hub soil band:** `MOIST`, hub median 881 raw counts, with the provisional
  reference band disclaimer.
- **Relative moisture %:** "Calibration needed (no measured dry and wet soil
  references)".

The Cockpit numbers (892, 881) differ from step 6 (876, 886) because they were
read a few minutes later.

Michael kept screenshots of the terminal and of Cockpit. They are not committed.

**Step 7, stop by hand:** `stopped: inactive, enabled: disabled`. The Pi stayed
powered on.

## Verdict

**It worked:**
- the build and tests passed;
- the hub recovered the existing log with nothing removed;
- both sensors gave valid `LIVE` readings;
- the hub wrote `soil_moisture_band=MOIST` with `soil_moisture_refs=provisional`;
- Cockpit showed the band, with the soil reading `LIVE, CURRENT`;
- the product stayed disabled at boot.

**Not shown by this run:**
- `WATER` or `CHECK_SOIL_PROBE` on real hardware (the soil was moist);
- any light verdict (`COLLECTING`);
- running beyond about 5½ minutes.

All the limits in `README.md` and `EVALUATION.md`, section 6, still apply.
