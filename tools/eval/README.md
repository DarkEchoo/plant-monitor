# Evaluation tools

These scripts produce the measurements in [`EVALUATION.md`](../../EVALUATION.md).
They are evaluation tooling, not part of the product: none of them runs on
the device during monitoring, and none contains an OS mechanism we are
graded on. Every analysis script is **read-only** (it only reads logs), and
every result line starts with the data label of the lines it used: `LIVE`,
`SIMULATED`, `MIXED` or `UNLABELED`. Percentiles are nearest-rank, as in
`plant-soak-report`.

## Analysis scripts

| Script | Input | Output |
|---|---|---|
| `capture-timing.sh RUN_DIR [FROM TO)` | `light.log` and `soil.log` from `plant-capture` | Wake-up delay (`mono_ns − scheduled_mono_ns` on heartbeat lines, tick 0 left out) and spacing between samples of one run, per sensor. Optional monotonic window, end **exclusive** |
| `cpu-window.sh RECORDER_LOG [FROM TO]` | `recorder.log` from `plant-soak-recorder` | Per process: CPU time and CPU % of one core between the first and last sample in the window, RSS min/max, open FDs. Window end inclusive |
| `flush-timing.sh HUB_LOG` | `hub.log` from `plant-hub` | For batches flushed by the 59 s timer: `store_sync` time − first record's `accepted` time − 59 s. An upper bound on `write` + `fdatasync` (it also spans the hub's wake-up and any socket reads in that loop pass) |
| `latency-window.sh RUN_DIR [FROM TO)` | `hub.log`, `light.log` and `soil.log` | Sample-to-storage latency per sensor for readings whose capture `mono_ns` is in the window (end **exclusive**): the `store_sync` time that covers the reading − its sample time. Uses the hub's `accepted` lines, not the storage file. The join is exact only with one hub start and no capture `hub_drop` line (both counted on its summary line); a latency over 60 s cannot be a correct match and is counted as `implausible_over_60s` and left out. Without a window it gives `plant-soak-report`'s values exactly for both runs |
| `rss-plot.sh RECORDER_LOG` | `recorder.log` | The SVG of each process's RSS. Fails if light and soil RSS ever differ, since it draws them as one line. Its text and axes are written for the Dec 4-6 soak: it fails if the data do not match them |

## Reproducing `EVALUATION.md`

The raw logs are not in git. They are on the Pi and on Michael's Mac
(`~/CS370/plant-monitor-evidence/`), each with a checksum manifest: check it
first. Run every command below from the repository's top folder; the
checks use subshells, so they do not change the folder. The loaded test's
`MANIFEST.sha256` uses relative paths (21 OK expected). The soak manifest
lists absolute Pi paths, so on a copy, rewrite them first (10 OK expected).

The M5 evidence bundle holds the loaded-test folder, the soak's
`recorder.log` (at the bundle's `soak-20261204-173359/recorder.log`) and the
reboot and Wi-Fi evidence. From it, every loaded-test command and the soak
CPU and figure commands can be rerun. The soak's `capture-timing.sh` and
`flush-timing.sh` rows and the daily light lines need the soak's
`hub.log`, `light.log` and `soil.log`, which are only on the Pi and
Michael's Mac.

```sh
SO=~/CS370/plant-monitor-evidence/soak-20261204-173359
LT=~/CS370/plant-monitor-evidence/loadtest-20261207-143459

# Checksums
( cd "$LT" && shasum -a 256 -c MANIFEST.sha256 )
( cd "$SO" && sed -e 's#  /var/lib/plant-monitor/#  var-lib-plant-monitor/#' \
    -e 's#  /home/plantmonitor/#  home/#' \
    home/plant-monitor-evidence/manifest-soak-20261204-173359.sha256 | shasum -a 256 -c - )

# Section 1: soak 48 h window (recorder start_mono_ns + 48 h)
tools/eval/capture-timing.sh $SO/var-lib-plant-monitor/run 6510183161200 179310183161200
# Section 1: loaded window, LOAD_FROM to LOAD_TO + 1 (from the test's NOTE.txt)
tools/eval/capture-timing.sh $LT/run 255064741554143 256834741554144
# Section 1: same-session idle, load end + 60 s to the recorder's stop
tools/eval/capture-timing.sh $LT/run 256916730414985 262723841279123

# Section 2: CPU and RSS
tools/eval/cpu-window.sh $SO/home/soak-20261204-173359/recorder.log 6510183161200 179310183161200
tools/eval/cpu-window.sh $LT/recorder/recorder.log 255064741554143 256834741554143

# Section 3: latency inside the loaded window, LOAD_FROM to LOAD_TO + 1
tools/eval/latency-window.sh $LT/run 255064741554143 256834741554144
# Section 3: daily light, two advice lines exactly 24 h apart
grep -E 'event=advice mono_ns=(92863763969474|179263763970616) ' $SO/var-lib-plant-monitor/run/hub.log

# Section 5: batch write + fdatasync upper bound
tools/eval/flush-timing.sh $SO/var-lib-plant-monitor/run/hub.log
tools/eval/flush-timing.sh $LT/run/hub.log

# Figure: must be identical to the committed file
tools/eval/rss-plot.sh $SO/home/soak-20261204-173359/recorder.log | cmp - docs/evaluation/soak-rss.svg
```

Expected (first lines, light; the soil lines are in `EVALUATION.md`):

```
LIVE n=17280 min_ns=64082 p50_ns=99573 p95_ns=127886 p99_ns=137014 max_ns=247639     # soak wake-up delay
LIVE n=178 min_ns=78416 p50_ns=82030 p95_ns=295635 p99_ns=2474152 max_ns=2475278     # loaded wake-up delay
LIVE role=hub pid=4795 samples=2880 elapsed_s=172740 cpu_ms=9830 cpu_pct=0.0057 ...  # soak CPU
LIVE sensor=light latency n=177 min_ns=8835939995 p50_ns=28843070817 p95_ns=58838964110 max_ns=58843059263  # loaded-window latency
LIVE age_flush_excess_ns n=3017 min=4632335 p50=12073088 p95=18134275 p99=33512569 max=120192181 negative=0
```

The two advice lines show `light_mlx_hours_24h=3100648` (coverage 96) and
`4666877` (coverage 99), in millilux-hours.

Sections 3 and 4 come from `plant-soak-report` (its output for the soak is
committed in `docs/reviews/M4-48h-soak-evidence/`) and from the Pi results
files under `docs/reviews/`.

## Loaded-test procedure (`loadtest/`)

The scripts used for the 30-minute loaded test on 2026-12-07. Each one
exits non-zero on its first failed check; run the next one only after a
`PASS`. Run them on the Pi, detached (`setsid nohup bash SCRIPT ARGS >
OUT 2>&1 < /dev/null &`), from a folder outside the test folder, so a
laptop going to sleep cannot interrupt a wait.

| Step | Script | What it does |
|---|---|---|
| 1 | `b1-precheck.sh` | Read-only: unit inactive and disabled, no `plant-`, `yes` or `vmstat` process, clean `v0.1.0`, only 0x23 and 0x36 on bus 1, free space, idle load, soak manifest 10/10 |
| 2 | `b2-setup.sh` | New `~/loadtest-<time>` folder, `thermal-monitor.sh`, `NOTE.txt` with the starting temperature and throttle flags |
| 3 | `b3-start.sh T` | Supervisor with the unit's child arguments but test folders, then the recorder; checks 5 processes, all inside `T` |
| 4 | `b4-load.sh T` | Temperature and `vmstat` monitors, 4 × `timeout 1800 yes`; marks `LOAD_FROM_MONO_NS` |
| 5 | `b5-mid.sh T` | Read-only halfway check |
| 6 | `b6-endwindow.sh T` | Marks `LOAD_TO_MONO_NS` 1700–1790 s into the load, then waits for the load to end |
| 6r | `b6r-reconstruct.sh T` | Used instead of step 6 on 2026-12-07 (see below) |
| 7 | `b7-stop.sh T` | Recorder, then supervisor, then monitors; waits until each has exited |
| 8 | `b8-report.sh T` | `plant-soak-report`, the folder's `MANIFEST.sha256`, soak manifest and unit re-check |
| — | `b-abort.sh T` | Emergency stop of this test's processes only |

**What happened on 2026-12-07.** Steps 5 and 6 were timed with `sleep` on
the Mac, which went to sleep, so step 5 ran 79 minutes after the load
started and failed (the load had ended, as designed). Step 6 was never run.
`b6r-reconstruct.sh` rebuilt `LOAD_TO_MONO_NS` from the test's own logs and
wrote the method to `NOTE.txt`. Step 7's last check reported a false
failure: its pattern `event=supervisor_exit status=0` missed the
`mono_ns=` field between the two. The stop itself had succeeded, a
re-check passed, and the pattern is corrected in this copy.
