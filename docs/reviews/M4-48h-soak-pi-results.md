# M4: 48-hour soak on the Pi with live sensors (v0.1.0)

Date: 2026-12-04 17:33 CST to 2026-12-06 19:51 CST. Raspberry Pi 3 B+
(`plant-monitor`), kernel `6.18.50-plantmonitor-va48`, systemd 257
(257.13-1~deb13u1). Code: `~/plant-monitor` at tag `v0.1.0`
(c38b0963c6d65c47b32dc7e13d26e70ff9294bd9), not rebuilt during the soak.
Service `plant-monitor@plantmonitor.service` (the unit in
`deploy/systemd/`), recorder and report as in `deploy/systemd/README.md`
"48-hour soak". Every reading is **LIVE**, from the real BH1750 (light)
and STEMMA soil sensor on bus 1: the report counts `simulated=0` in every
input and `simulated_records=0` in storage. Run by Michael (sudo steps,
recorder and service stop, report) and Claude Code (checks and the fault
injection, over SSH).

**Result: measured outcomes (no pass/fail verdict).** We had not set
numerical pass/fail limits before the run, so this file reports the
measured results only. (`docs/design.md` says the team sets those limits
before the 48-hour test; its `TODO(team)` for numerical targets is still
open.) The service and recorder ran for about 50 hours with no reboot, no
systemd restart, no hang and no lost reading. In the official 48-hour
window (2026-12-04 17:33:59 to 2026-12-06 17:33:59 CST) there were
**0 lost readings, 0 gaps and 0 restarts of any process**, and no fault.
One fault was then injected **after the first 48 hours, during the same
continuous run** (`kill -9` of the light capture at 18:15:02); the
supervisor detected it, restarted the capture after 1 s, and the light
sensor recorded normally until the recorder stopped (1 h 34 min later)
and the service stopped (1 h 36 min later). The final report, which
covers the whole 50-hour run, has 0 lost readings and exactly **two
findings, both expected results of that fault**.

## Times

| What | Start (CST) | End (CST) | Duration |
|---|---|---|---|
| Service (supervisor PID 4789) | 2026-12-04 17:33:12 | 2026-12-06 19:51:05 | 50 h 17 min 53 s |
| Recorder (PID 4867) | 2026-12-04 17:33:59 | 2026-12-06 19:49:16 | **50 h 15 min 17 s** (`duration_ns=180917180459439`) |
| Official 48-hour window | 2026-12-04 17:33:59 | 2026-12-06 17:33:59 | 48 h |
| Fault: `kill -9` light capture | 2026-12-06 18:15:02.516 | | 41 min after the window ended |
| Observation after the fault | 18:15:02 | 19:49:16 (recorder stop) | 1 h 34 min |

The recorder ran from its start to `kill -TERM` (19:49:16.39; exited by
19:49:17.41). The service was then stopped with `sudo systemctl stop`
(requested 19:50:58.25, returned 19:51:05.93), and the report ran at
19:52:46. The unit was disabled afterwards (checked `disabled`, 19:56), so
a reboot cannot append to the soak logs.

## Checks before stopping (read-only)

At 18:10 to 18:11, after the 48-hour mark, with nothing stopped. These
checks were run by Claude Code over SSH (recorded in its session
transcript, not in the note); the same values are in the raw
`recorder.log` and `supervisor.log`:

- Pi up since 2026-12-04 15:45:29 (no reboot); service `active`,
  `NRestarts=0`, `UnitFileState=enabled`; supervisor, hub and both
  captures still the PIDs started at 17:33:12; recorder PID 4867 running.
- Recorder: 2,918 samples by 18:11 (sample 2,918 at 18:10:59), at most 60.000 s apart, every sample
  `matched=4 unclassified=0 scan_errors=0`, every process `restarts=0`.
- `supervisor.log`: only `supervisor_start`, `previous_run state=none`,
  `state_written`, 3 `child_start`, 3 `heartbeat_first` and status lines:
  no `child_hung`, `child_exit`, `child_degraded` or restart.
- 0 light or soil `sample` lines without `valid=1`.

No fault had been injected, and the repo does not specify one for the
soak. Michael chose `kill -9` of the light capture.

## Fault injection and recovery

Exact commands, checks and output are in
[`M4-48h-soak-evidence/NOTE-20261206-soak-fault-injection.txt`](M4-48h-soak-evidence/NOTE-20261206-soak-fault-injection.txt).
The script refused to send the signal unless PID 4796 was
`plant-capture --sensor light` with parent 4789 (the supervisor). Both
were true.

| Time / `mono_ns` | Event |
|---|---|
| 181763944739485 | Last light reading of the old capture (`seq=17531`, `valid=1`, 629.167 lux) |
| 18:15:02.515988159 CST | `kill -9 4796` sent (exit status 0) |
| 181773473424497 | `child_exit name=light pid=4796 signal=9 end=crashed stop_requested=0 hb_valid=17531` |
| +0.000055 s | `restart_scheduled name=light failures=1 delay_ns=1000000000` |
| +1.004 s | `child_start name=light pid=8519 attempt=2` |
| +1.006 s | `heartbeat_first name=light pid=8519 state=OK after_ns=4716518` (4.7 ms after start) |
| +1.187 s | New capture's first reading (`seq=1`, `valid=1`, 628.333 lux), then `hub_connect` |
| same | Hub: `conn_sensor sensor=light first_source_sequence=1` and `possible_gap ... previous_last_source_sequence=17531 first_source_sequence=1` |

The time between the last old reading and the first new one was 10.7 s,
under the report's 1.5-interval (15 s) time-gap limit, so no reading was
missed: the old capture was killed between two readings.

From the restart to the stop (check at 19:48, plus the report):

- Light PID 8519 never restarted or hung: no supervisor event other than
  status lines until the stop, and 0 `child_hung` in the whole log. The
  supervisor's status line read `running=3 restarts=1 degraded=0
  hangs=0` in all 577 status lines after the restart. The recorder saw
  `role=light pid=8519 restarts=1` in all 95 of its later samples.
- 560 light readings by 19:48 (577 readings by the stop), all
  `valid=1 i2c=OK`, at most 10.00 s apart. Soil, untouched: 94 readings,
  all valid, 60.00 s apart.
- The hub accepted every reading (654 in that period, 0 dropped).

The note also contains two heartbeat counts of 0 from a wrong `grep`
(supervisor `event=heartbeat` lines are the supervisor's own status lines
and name no child). The note explains this in two corrections, appended
at the time. Nothing in the note was edited afterwards.

## Final report (`plant-soak-report`, exit 0, empty stderr)

Full output:
[`M4-48h-soak-evidence/soak-20261204-173359-report.txt`](M4-48h-soak-evidence/soak-20261204-173359-report.txt).
It covers the whole recorder run (50 h 15 min), including the fault.

| Area | Result |
|---|---|
| Inputs | All 5 `status=ok`; `simulated=0`, `unlabeled=0` everywhere. `unknown_label=1` in the recorder log is its `UNKNOWN`-labelled `event=start` line, as designed. |
| Run | `stop=yes stop_reason=signal boot_changed=0 uninterrupted=yes` |
| Recorder | `samples=3017 expected_samples=3017`, max spacing 60.000123 s, `spacing_gaps=0 missed_samples=0 late_lines=0`, 0 errors |
| Processes | hub, soil, supervisor: present 3017/3017, `restarts=0`, one instance. light: present 3017/3017, `restarts=1`, two instances (4796: 2,922 samples; 8519: 95). No zombie, stopped or missing sample. |
| Memory and FDs | Flat for every instance (RSS hub 1484 kB, captures 1540 kB, supervisor 1456 to 1460 kB; FDs hub 9, captures 6, supervisor 12, unchanged) |
| Program runs | hub 1 start, exit 0; soil 1 start, `STOPPED`; light 2 starts, 1 exit `STOPPED`, 1 `no_exit` (the killed run) |
| Storage | 1 file, 21,127 records (18,108 light + 3,018 soil + 1 START), `bad=0 tail_bytes=0 sequence_breaks=0` |
| Recovery | 1 event at the start, `result=OK` (empty folder) |
| Light | 18,108 attempts, stored and valid; `lost=0 unknown=0 sample_seq_gaps=0 hub_drops=0`; `detected_gaps=0 time_gaps=0`; `possible_capture_restarts=1 possible_gap_lines=1` |
| Soil | 3,018 attempts, stored and valid; `lost=0 unknown=0`, no gaps |
| Cross-check | hub accepted lines = stored, for both sensors |
| Latency (sample to `fdatasync`) | light p50 29.0 s, p95 58.8 s, max 59.0 s; soil p50 59.0 s, max 59.1 s. Expected from the 59 s batch policy (`docs/design.md`, "Sample-to-storage latency"). |
| Findings | `findings=2` (below) |

`planned` (light 18,092, soil 3,016) counts intervals in the recorder's
window; `attempts` (18,108 and 3,018) is higher because the captures ran
from 17:33:12 to 19:51:05, longer than the recorder.

### The two findings, both expected

1. `finding code=process_restart role=light count=1`: the supervisor's
   restart of the light capture after the injected `kill -9`.
2. `finding code=run_without_exit program=light count=1`: the killed
   capture (PID 4796) could not log an `exit` line, because SIGKILL
   cannot be caught. Its other run (8519) logged `exit result=STOPPED`.

No other finding: no loss, no gap, no hub restart, no hang, no counter
reset.

## Ordered stop

`supervisor.log` after `sudo systemctl stop`: `stop_requested signal=15`;
`child_term` light 8519 and soil 4797 (`group=first`), both
`exit_status=0 end=stopped`; then `child_term` hub (`group=last`),
`exit_status=0`; `state_written state=stopped`;
`supervisor_exit status=0 log_failures=0`. The hub's closing lines include
`store_close result=OK stored_through=21127`, `final_counts ...
buffered=0`, `exit status=0`. Both captures logged
`exit result=STOPPED errno=0` and `hub_disconnect reason=shutdown`.
systemd: `Result=success`, `ExecMainStatus=0`, `NRestarts=0`.

## Evidence

Checksums of the raw files were taken after the stop and before the
report, then the report's was added (10 entries):
[`M4-48h-soak-evidence/manifest-soak-20261204-173359.sha256`](M4-48h-soak-evidence/manifest-soak-20261204-173359.sha256).
`sha256sum -c` passed for all 10 entries at 19:53. The manifest does
**not** list `data/hub.lock` (an empty lock file), the note, the report's
stderr, or itself.

In this folder, byte-for-byte copies. The report's hash is in the
manifest; the other three were compared with `sha256sum` run on the Pi
right after copying (2026-12-06, about 19:57), and matched:

| File | SHA-256 |
|---|---|
| `soak-20261204-173359-report.txt` | `227af1c1fc5f8fb7f24c1c8d49cb6e199acf19955a9c011c548cba09f745fd8e` |
| `soak-20261204-173359-report.stderr` (empty) | `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855` |
| `NOTE-20261206-soak-fault-injection.txt` | `dfca76360702f14cc5d54dec7146cd5ce402fef642c68195517a70c66a3ce6b0` |
| `manifest-soak-20261204-173359.sha256` | `d160622f6cb20942e3d8f97b8fd25f827db1bb95364e4116e43e2f873e4b7454` |

Raw files (about 40 MB, **not in git yet**), on the Pi:

- `/var/lib/plant-monitor/run/`: `hub.log`, `light.log`, `soil.log`,
  `supervisor.log`, `supervisor.state`, `supervisor.lock`
- `/var/lib/plant-monitor/data/plant-0000000000000001.log` (storage) and
  `hub.lock`
- `~/soak-20261204-173359/recorder.log`, `~/soak-20261204-173359.stdout`
  (empty)

All of them were also copied to Michael's Mac
(`~/CS370/plant-monitor-evidence/soak-20261204-173359/`, Pi paths kept
under `var-lib-plant-monitor/` and `home/`, plus the note and manifest
under `home/plant-monitor-evidence/`). With `/var/lib/plant-monitor/`
mapped to `var-lib-plant-monitor/` and `/home/plantmonitor/` to `home/`,
`shasum -a 256 -c` passed for all 10 manifest entries. `hub.lock` and
the stderr (both empty, `e3b0c442…b855`), the note and the manifest
were compared with the Pi by hash instead. The Pi originals are
unchanged. Until the archive below is made and its decision settled,
any claim here beyond the report and the note rests on these raw files,
which are only on the Pi and Michael's Mac.

### Plan for the raw logs in the final submission

1. Keep the Pi folders exactly where they are until grading is over. Do
   not start the service or move `/var/lib/plant-monitor` aside before
   step 3 is done (only the "Keeping old evidence" steps may move it).
2. Michael makes one archive from the Mac copy, without macOS metadata
   (`._*` files, extended attributes), and records its checksum:

   ```sh
   cd ~/CS370/plant-monitor-evidence
   COPYFILE_DISABLE=1 tar --no-xattrs -cJf soak-20261204-173359-raw.tar.xz soak-20261204-173359
   shasum -a 256 soak-20261204-173359-raw.tar.xz
   ```

   Then he unpacks it into a new empty folder and, from its top
   `soak-20261204-173359/` folder, runs the manifest check with the path
   mapping above (all 10 entries must pass), and compares `hub.lock`,
   the stderr and the note with the hashes in this file.
3. **To decide (Michael and Jesse):** commit the archive here under
   `docs/reviews/M4-48h-soak-evidence/` in a separate PR, or attach it to
   the final submission (or a GitHub release of `v0.1.0`). Either way,
   record its SHA-256 in this file.
4. Also keep the raw Claude Code `.jsonl` transcripts of the sessions
   that ran the soak, as for every milestone.

## Not covered

- The soil-unplugged DEGRADED check, reboot timing with a large log and
  Wi-Fi-off check are separate tests (`deploy/systemd/README.md`), not
  part of this soak.
- Only one fault type was injected (a capture SIGKILL), after the first
  48 hours. The 48-hour window itself contains no fault, and the recovery
  evidence covers the 1 h 34 min after that one SIGKILL. If the course
  rubric expects a fault during the 48-hour window, this run does not
  show that. Hub and supervisor crashes were tested in Pi tests 2 to 4
  (`M4-systemd-service-pi-results.md`), not in this soak.
- `store_sync` lines carry no duration, so `fdatasync` stall times were
  not measured. No hub hang occurred, so no stall reached the 30 s
  heartbeat limit.
- No numerical pass/fail limits were set before the run (see "Result").

## Reviews

- Fresh-context agent review: a short spot-check, not a full check of
  every number. Its scope, findings and what we corrected are in
  [`M4-48h-soak-agent-review.md`](M4-48h-soak-agent-review.md).
- Partner review: Jesse's review and approval are needed before this
  merges.
