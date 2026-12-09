# Plant Monitor: evaluation (M5)

Raspberry Pi 3 B+ (`plant-monitor`), kernel `6.18.50-plantmonitor-va48`,
code `v0.1.0` (c38b0963c6d65c47b32dc7e13d26e70ff9294bd9). Every result here
is **LIVE**: it comes from the real BH1750 (0x23) and STEMMA soil sensor
(0x36) on I2C bus 1, unless a row says **SIMULATED**. Each number names its
evidence file. Two runs give most of the numbers:

| Run | When (CST) | What | Evidence |
|---|---|---|---|
| **Soak** | 2026-12-04 17:33 to 12-06 19:51 | The installed systemd service, about 50 h, no reboot. Official window: the recorder's first 48 h (Dec 4 17:33:59 to Dec 6 17:33:59). One fault injected **after** that window. | [`docs/reviews/M4-48h-soak-pi-results.md`](docs/reviews/M4-48h-soak-pi-results.md), report and fault note in [`docs/reviews/M4-48h-soak-evidence/`](docs/reviews/M4-48h-soak-evidence/) |
| **Loaded test** | 2026-12-07 14:35 to 16:44 | The same programs and binaries, started by hand under `plant-supervisor` in `~/loadtest-20261207-143459`. Load: 4 × `timeout 1800 yes > /dev/null` from 14:36:25, four processes for the four cores (not pinned; `vmstat` shows 0 % idle). The service stayed stopped and disabled. | Raw folder on the Pi and Michael's Mac, and in the M5 evidence bundle (`MANIFEST.sha256`, 21 files) |

The binaries in `~/plant-monitor/build` were built by `make` at `c8bb869`
on 2026-12-04, whose `src/`, `include/` and `Makefile` equal `v0.1.0`'s
(dates read on the Pi for [`M4-systemd-reboot-wifi-pi-results.md`](docs/reviews/M4-systemd-reboot-wifi-pi-results.md)),
and the soak used them without a rebuild
([`M4-48h-soak-pi-results.md`](docs/reviews/M4-48h-soak-pi-results.md)).
That the loaded test ran the same binaries is inferred: its precheck
confirmed a clean `v0.1.0` checkout and that the programs it started from
`~/plant-monitor/build` were executable, but did not check their dates.
No binary hashes were recorded. Since `v0.1.0`, the behaviour changes
in `src/`, `include/` and `Makefile` are the provisional soil-moisture
estimate (#44, `87a6968`) and the 500-count dry-soil threshold with
`WATER` advice (#49), which these runs did not include. The other
changes there, and in `deploy/`, are comments and documentation (#43).
**No pass/fail limits were set
before either run** (the `TODO(team)` in `docs/design.md`, "Evaluation
plan", is still open), so this file reports measurements, not verdicts.

**How to read the tables.** "Measured" means the value was read from logs
of a real run. "Reasoned" means we argue it from the design or from
arithmetic on measured counts, and did not measure it. Percentiles are
nearest-rank (rank = ⌈p·n/100⌉), the same method as `plant-soak-report`.

## 1. Timing: idle and loaded CPU

**What is measured.** Each capture process sleeps with
`clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` to an absolute 10 s tick,
then reads the clock and logs a heartbeat before any sensor work. The
**wake-up delay** is `mono_ns − scheduled_mono_ns` on that line (tick 0 is
left out: no sleep comes before it). The **spacing** is the time between
two consecutive capture attempts (`sample` lines) of one capture run.
Every attempt in these windows was valid and stored, so it is also the
spacing of stored readings. Both sensors tick every 10 s; soil measures on
every 6th tick.

**Windows.**
- **Idle (soak):** the official 48 h window, 17,280 ticks per sensor.
- **Loaded:** from `LOAD_FROM_MONO_NS=255064741554143` (marked live, 8.0 s after the load started) to `LOAD_TO_MONO_NS=256834741554143` (1,778 s after the load started, still under load), 178 light ticks.
- **Idle (same session):** the 1.6 h after the load ended (from load end + 60 s to the recorder's stop), as a check that the soak baseline still applies.

**The loaded window's end was reconstructed, not marked live.** The step
that should have marked it was timed on a laptop that went to sleep, so
it ran after the load had ended. The end was rebuilt from the test's own
logs: the light samples' `wall_ns − mono_ns` offset (drift 105 ns over the
run) converts the logged load start to monotonic time, and the end is
`LOAD_FROM + 1770 s`, which is a light tick. Every `vmstat` row from the load
start to 10 s past that end shows 0 % idle. The method and every value are
in the test's `NOTE.txt`, under "RECONSTRUCTED".

**Wake-up delay (µs), measured:**

| Sensor, run | n | min | p50 | p95 | p99 | max | missed ticks |
|---|---|---|---|---|---|---|---|
| Light, idle (soak 48 h) | 17,280 | 64.1 | 99.6 | 127.9 | 137.0 | 247.6 | 0 |
| Light, idle (same session) | 580 | 80.4 | 107.0 | 117.1 | 137.6 | 354.9 | 0 |
| **Light, loaded** | 178 | 78.4 | 82.0 | 295.6 | 2,474.2 | 2,475.3 | 0 |
| Soil, idle (soak 48 h) | 17,280 | 50.2 | 92.3 | 104.2 | 111.1 | 212.5 | 0 |
| Soil, idle (same session) | 580 | 80.6 | 107.3 | 119.6 | 137.1 | 324.1 | 0 |
| **Soil, loaded** | 177 | 78.7 | 82.3 | 87.5 | 2,474.3 | 2,477.1 | 0 |

**Spacing between capture attempts (s), measured:**

| Sensor, run | n | min | p50 | p99 | max |
|---|---|---|---|---|---|
| Light, idle (soak 48 h) | 17,279 | 9.795770 | 9.999999 | 10.000123 | 10.204639 |
| **Light, loaded** | 176 | 9.996383 | 9.999998 | 10.002310 | 10.003653 |
| Soil, idle (soak 48 h) | 2,879 | 59.999841 | 60.000000 | 60.000077 | 60.000149 |
| **Soil, loaded** | 28 | 59.999752 | 59.999997 | 60.000372 | 60.000372 |

**What the load changed.**
- **The tail grew.** 12 of the 355 loaded wake-ups (8 light, 4 soil) took about 2.47 ms, against an idle soak maximum of 0.25 ms. Another 31 light wake-ups took 0.2–0.3 ms. The 2.47 ms values are nearly identical, which suggests a fixed scheduler time slice; we did not investigate the cause.
- **The median did not grow** (82 µs loaded, 92–107 µs idle). A possible reason is that busy cores never enter a deep idle state; this was not measured.
- **No deadline was missed**, under load or idle: `missed_ticks=0` in every run. The worst loaded delay is 0.025 % of the 10 s tick.
- **The one idle spacing outlier is a slow sensor transfer, not late scheduling.** At light tick 16640 the wake-up was on time (107 µs), but the reading took 385.5 ms from its heartbeat, against a median of 181.2 ms over the 48 h window (heartbeat to `sample` line, 17,280 readings). It was valid, with no I2C error. The same session's idle period had one such reading (927 ms).

**Temperature during the load, measured** (`thermal.txt`, one sample every 10 s, 176 in the window): 53.7 °C minimum, 70.9 °C median, 73.6 °C maximum, against 45.1 °C before and after. The firmware's **soft temperature limit** flag (`vcgencmd get_throttled` = `0x80008`) was set in 171 of 176 samples, from about 50 s into the load. The under-voltage, frequency-capped and throttled flags were never set. Linux's `scaling_cur_freq` read 1.4 GHz throughout, but that is the requested frequency: **the real ARM clock under the soft limit was not measured.**

## 2. CPU and memory per process

From `plant-soak-recorder` (`/proc/PID/stat` and `/proc/PID/status` every
60 s). CPU time is `utime + stime`, counted in 10 ms ticks, so a single
process's total in a 28-minute window is only a few ticks. Measured:

| Process | Soak 48 h: CPU time | CPU % | Loaded window (1,680 s): CPU time | CPU % | RSS (kB) soak / loaded | Open FDs |
|---|---|---|---|---|---|---|
| hub | 9.83 s | 0.0057 | 50 ms | 0.0030 | 1,484 / 1,476 | 9 |
| light capture | 10.18 s | 0.0059 | 70 ms | 0.0042 | 1,540 / 1,464 | 6 |
| soil capture | 3.29 s | 0.0019 | 30 ms | 0.0018 | 1,540 / 1,416 | 6 |
| supervisor | 7.54 s | 0.0044 | 20 ms | 0.0012 | 1,456 / 1,456 | 12 |

CPU % is of one core. The load did not measurably raise our processes' CPU
use, at this 10 ms resolution. **Memory did not grow.** Over the whole soak,
each process's RSS and peak RSS stayed the same, apart from one 4 kB step
in the supervisor (1,456 to 1,460 kB) at the first sample after it
restarted the light capture. Open FDs did not change.

![RSS of each process over the 50-hour soak](docs/evaluation/soak-rss.svg)

*Figure: the recorder's `rss_kb` for each process, every 60 s for 50.3 h
(3,017 samples per process). Light and soil are one line because their
RSS was identical in every sample. The y-axis starts at 1,400 kB.*

## 3. Sample rates, missing or duplicated readings, and daily light

Planned counts the 10 s (light) and 60 s (soil) intervals in the recorder's
window. Attempts are capture `sample` lines; the captures ran slightly
longer than the recorder, so attempts can exceed planned. Measured by
`plant-soak-report`, which joins every sample to its stored record by
monotonic time and source sequence number:

| Run | Sensor | Planned | Attempts | Stored and valid | Lost | Detected gaps | Time gaps > 1.5 intervals | Possible gaps |
|---|---|---|---|---|---|---|---|---|
| Soak (50 h) | light | 18,092 | 18,108 | 18,108 | 0 | 0 | 0 | 1 (the injected restart) |
| Soak (50 h) | soil | 3,016 | 3,018 | 3,018 | 0 | 0 | 0 | 0 |
| Loaded test (2.1 h) | light | 775 | 776 | 776 | 0 | 0 | 0 | 0 |
| Loaded test (2.1 h) | soil | 130 | 130 | 130 | 0 | 0 | 0 | 0 |

In both runs the hub's `accepted` count equals the stored count, with 0
rejected, 0 dropped by the captures, 0 bad records and 0 sequence breaks.
Inside the soak's 48 h window there were 0 restarts of any process.

**Duplicated readings: none, in both runs.** The report joins capture
samples and stored records in time order. Every stored record matched
exactly one sample (`matched` = `stored` = `sample_lines`), with 0
`mismatched` and 0 `stored_without_sample`; a second stored copy of a
reading would be counted in `stored_without_sample`. Each capture run's
sequence numbers had no gaps (`sample_seq_gaps=0`). Measured. The report's
`duplicate_samples=0` is a different check: the recorder never saw a second
hub or capture process that could write the same log.

**Sample-to-storage latency** (record time to the `fdatasync` that stored
it) is set by the 59 s batch timer, not by load. Light: p50 29.0 s, p95
58.8 s, max 59.0 s in the soak; inside the loaded window (readings taken
from `LOAD_FROM` to `LOAD_TO`, n = 177), p50 28.8 s, p95 58.8 s, max
58.8 s. Over the whole 2.1 h loaded run, which was mostly idle, it was
p50 28.9 s, p95 58.8 s, max 59.0 s (n = 776). Soil's p50 is 59.0 s in all
three. The soak and whole-run values are `plant-soak-report`'s; the
loaded window's come from `tools/eval/latency-window.sh`, which gives the
report's values exactly for both whole runs. Its join is exact only with
one hub start and no dropped readings, which held in both runs, and it
found no latency over 60 s (which it would leave out as implausible).

**Daily light at one location.** Each advice line from the hub logs the
light total of the last 24 complete hours (`light_mlx_hours_24h`, by the
hub's monotonic hours). Two lines exactly 24 h apart in the soak give two
back-to-back periods, each about 16:45 to 16:45 CST:

| Period | Light total | Coverage | Saturated readings |
|---|---|---|---|
| Dec 4–5 | 3,101 lux-hours | 96 % (the hub started at 17:33) | 0 |
| Dec 5–6 | 4,667 lux-hours | 99 % | 0 |

The second day measured 51 % more light, though the first was covered for
96 % of its hours and the second for 99 %. These totals are measured
(LIVE), but two days are too few to judge consistency, and we cannot say
why they differ: the weather and room lighting were not recorded, and the
soak results do not record whether the sensor was moved.

## 4. Fault injection and recovery

**The soak's only fault came after its first 48 hours** (41 min after the
window ended), but during the same continuous run. The 48 h window itself has
no fault. All rows are LIVE and measured unless they say otherwise.

| Fault | Detection | Recovery | Readings lost | Source |
|---|---|---|---|---|
| `kill -9` light capture (soak, after 48 h) | `child_exit signal=9` at once | restart 1.004 s after the exit; first heartbeat 4.7 ms later; first reading 1.187 s after the exit | 0 (killed between readings; next reading 10.7 s after the last). Soil untouched. Hub logged `possible_gap` | soak results, fault note |
| `kill -9` light / soil / hub (Pi test 2) | exit status | each restarted after 1 s; first heartbeat 2.6 / 8.6 / 10.6 ms; hub `store_recovery result=OK` | hub kill: 4 light and 2 soil readings in its unsaved batch, as designed | `M4-systemd-service-pi-results.md` |
| `kill -STOP` light capture (Pi test 3) | `child_hung` about 27 s after the stop (30 s heartbeat limit) | SIGKILL 15 s after SIGTERM; restart after 1 s; first heartbeat 4.7 ms | no light readings were taken while it was stopped (about 43 s); the results file does not count them separately | same |
| `kill -STOP` hub (Pi test 3) | `child_hung` about 25 s after the stop | SIGKILL 10 s after SIGTERM; restart; recovery OK, numbering continued | 5 light and 1 soil, but only 1 got a capture `hub_drop` line. **Criterion not met as written**; both partners changed it on 2026-12-04, since the design has no acknowledgements | same |
| `kill -9` supervisor (installed service, Pi test 4) | systemd: main process killed | systemd restarted the service after 10 s; `previous_run state=unclean`; no orphaned process; hub recovery OK; no earlier reading missing | none. **Criterion not met as written:** systemd's `KillMode=mixed` SIGKILLed the hub instead of letting it exit cleanly. Both partners changed the criterion on 2026-12-04 (a clean hub exit is not required; `KillMode=mixed` kept, `deploy/systemd/README.md`), and the result meets the new one. This time the hub's records were already on disk; a crash at another moment can lose its unsaved batch (up to about 59 s) | same |
| Hub stopped, then SIGKILLed with a full batch | capture: `hub_drop reason=connect_failed`; supervisor not used | restart; `store_recovery` continued at the next unsaved number | 1 dropped while down (logged); 7 in the killed batch. All 35 samples accounted for | `M4-storage-recovery-hardware-results.md` (run on `3fb5df4` plus the then-uncommitted recovery change, not the `v0.1.0` build) |
| Torn write: one flipped byte and a 30-byte partial tail, on a **copy** of a LIVE log | recovery scan | kept 30 valid records, skipped the 1 damaged middle record, cut the 30-byte tail | only the damaged record | same |
| Reboot of the installed service (2026-12-04, 15:45) | shutdown: `stop_requested signal=15` | ordered stop first (captures, then hub, all exit 0, `store_close result=OK`); after boot the service started again, `previous_run state=clean_stop` with the old boot ID, hub `store_recovery result=OK valid_records=13 removed_bytes=0`, first heartbeats within 58 ms; `storage-dump` PASS (0 bad, 0 sequence breaks) | none stored. No readings were taken while it was down (light: 15:45:07 to 15:45:35, by the not yet synchronized wall clock). The START record and the first 3 light and 1 soil readings after boot are marked `clock_untrusted` until NTP synced at 15:46:13 | [`M4-systemd-reboot-wifi-pi-results.md`](docs/reviews/M4-systemd-reboot-wifi-pi-results.md); raw evidence on the Pi and in the M5 evidence bundle |
| Wi-Fi off for 5 min (`nmcli radio wifi off`, 15:50:33 to 15:55:33, same boot) | not needed: the product makes no network calls | nothing to recover; the test turned the radio back on and Wi-Fi reconnected 6 s later | 0: 30 light and 5 soil readings in the outage, all valid, exactly 10 s and 60 s apart, clock still `TRUSTED`; only routine log lines | same |

## 5. Our two OS mechanisms and their comparisons

`docs/design.md` ("Mechanism mapping") names two mechanisms. **D** is our own
storage layer: an append-only log of 48-byte records, written in batches of
up to 32 records or after 59 s, `fdatasync` after each batch, and a recovery
scan at start. **E** is the multi-process design: two capture processes send
readings to one hub over Unix-domain stream sockets, and a supervisor
restarts any child that exits or stops sending heartbeats.

| Mechanism | Chosen vs alternative | Evidence | Kind |
|---|---|---|---|
| D | **Batched `fdatasync` vs one sync per record.** Cost of batching: up to 59 s of latency, and up to 59 s of readings lost on power loss or SIGKILL | Latency above. Soak: 3,019 syncs for 21,127 records (median 7 records per sync); one sync per record would need 21,127. **Time from a batch becoming due to its `fdatasync` returning** (`store_sync` time − first record's `accepted` time − 59 s, for the batches flushed by the timer): soak p50 12.1 ms, p95 18.1 ms, p99 33.5 ms, max 120.2 ms (n = 3,017); loaded p50 13.6 ms, max 35.7 ms (n = 129). This also spans the hub's wake-up and any socket reads in that loop pass, so it is an upper bound on `write` + `fdatasync`; the two calls were not timed on their own. The longest was far below the 20–30 s that would trigger hang detection | **Measured** for our side (an upper bound). The per-record alternative's time and SD-card wear were **not measured**: 7× more syncs is arithmetic |
| D | **Append-only log with recovery vs rewriting in place** | A torn write only damages the end: recovery kept every earlier record (section 4). Hub restart time grows with log size: 175 ms at 20,000 records (0.96 MB, about one soak), 1.75 s at 200,000, 8.8 s at 1,000,000 | **Measured** (`M4-storage-recovery-hardware-results.md`, run on `3fb5df4` plus the then-uncommitted recovery change, not the `v0.1.0` build; the times are from `hub_start` to the first `heartbeat`, the first of two starts per size). The restart times used synthetic **SIMULATED** logs with a warm cache. Rewriting in place was not built: **reasoned** |
| E | **Separate processes vs one program** | Killing the light capture left soil reading normally, with 0 readings lost; a hub restart cost the captures only a reconnect | **Measured** (section 4). The single-program alternative was not built: **reasoned** |
| E | **Heartbeat pipe vs exit status alone** | A `kill -STOP` process never exits, so exit status alone never sees it. The heartbeat found a stopped capture in about 27 s and a stopped hub in about 25 s | **Measured** |
| E | **Small socket send buffer vs the kernel default** | 4,096-byte request (8,192 actual): 11 queued 48-byte readings before `EAGAIN`. Default 212,992 bytes: 278. A 1-byte request: 6. So a stalled hub shows up as drops after about 110 s of light readings, instead of hiding for about 46 min | **Measured** (Pi, 2026-12-02, in `docs/design.md`, "Socket and messages") |
| E | **`SOCK_STREAM` vs `SOCK_SEQPACKET`** | Fixed 48-byte messages give framing without `SEQPACKET`, and macOS has no `SEQPACKET` for Unix-domain sockets, so the tests also run on a Mac | **Reasoned** |

## 6. Limitations

- **No pass/fail limits** were agreed before the runs. This file measures; it does not judge.
- **One fault type in the soak**, a capture SIGKILL, injected after the 48 h window, with 1 h 34 min of observation after it. Hub and supervisor faults were tested in shorter runs.
- **The loaded window's end was reconstructed** from logs (section 1). The loaded run has 178 ticks per sensor, so its p99 rests on the top 2 values.
- **Real CPU clock under load not measured.** Only the soft-limit flag and the temperatures are known.
- **Reboot and Wi-Fi off ran once each**, on 2026-12-04 before the soak. Their results file, [`M4-systemd-reboot-wifi-pi-results.md`](docs/reviews/M4-systemd-reboot-wifi-pi-results.md), was written on 2026-12-07 from the evidence on the Pi (both checksum lists 8/8 OK). The outage lasted 5 minutes. A reboot with networking off, when the clock would stay untrusted, was not tested.
- **Not tested:** an unplugged sensor (DEGRADED), a real power loss, a cold page cache for recovery, and running for weeks (log size and retention).
- **The light capture's two slow readings** (385 ms and 927 ms) are unexplained; both were valid.
- **The analysis is uncalibrated.** Dry soil was never measured (`M4-sensor-calibration-results.md`), so `v0.1.0` had no "needs water" threshold (the 500-count threshold added later in #49 is a team choice, not a measurement). Lux has only the datasheet's ±20 % accuracy, and no plant's light target is set, so in the soak the hub's 3,019 advice lines were `NO_DATA` once (at start),
  `COLLECTING` 1,152 times and then `UNCALIBRATED` 1,866 times
  (`uncalibrated=light_target,soil_dry_threshold`), although it was
  measuring the light (for example, 5,694 lux-hours in the last 24 h at the
  close). The light-classification accuracy and plant-moving tests in the design's evaluation plan (`docs/design.md`, "Evaluation plan") were not run.
- **Daily light consistency rests on two days** (section 3), with no record of the weather or of whether the sensor was moved.
- **Raw logs are not in git.** The soak's raw logs (about 40 MB) and the loaded test's folder are on the Pi and Michael's Mac, with checksum manifests. The M5 evidence bundle (`M5-evaluation-evidence-20261207.tar.gz`, SHA-256 `eafbd94d…2063d0`), shared with Jesse, holds the soak's `recorder.log`, the loaded-test folder and the reboot and Wi-Fi evidence, but not the soak's hub, capture and storage logs. Numbers beyond the committed soak report depend on these copies until the raw logs are archived; the archive decision is still open.

## Reproducing these numbers

The read-only analysis scripts (`capture-timing.sh`, `cpu-window.sh`,
`flush-timing.sh`, `latency-window.sh`, `rss-plot.sh`) and the loaded
test's step scripts are in [`tools/eval/`](tools/eval/README.md), with the
exact command, window and expected output for every number in sections 1,
2 and 5, the loaded-window latency and daily light in section 3, and the
figure.
They read the raw logs, which must be archived for anyone else to rerun them.
