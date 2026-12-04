# M4: systemd service on the Pi with live sensors (Pi tests 1–4)

Date: 2026-12-04, 13:28–14:30 CST. Raspberry Pi 3 B+ (`plant-monitor`),
kernel `6.18.50-plantmonitor-va48`, systemd 257. Code: `main` at c8bb869
(#35 merged). Every reading here is **LIVE**, from the real BH1750 (0x23)
and STEMMA soil sensor (0x36) on bus 1; every line of every log checked
starts with `LIVE`. Run by Michael (sudo steps) and Claude Code (the
rest, over SSH).

**Result:** build, checks, start, restarts, hang detection, crash
recovery and the ordered stop all passed with live sensors. **Two
criteria in `deploy/systemd/README.md` were not met** (decisions for both
partners before the soak): (1) after `kill -9` of the supervisor, systemd
SIGKILLed the hub before it exited cleanly; (2) while the hub was
stopped, 5 light and 1 soil readings were lost without a `hub_drop` line.

**Not done yet** (deferred on purpose, to be run separately): the
soil-unplugged DEGRADED check (needs the Pi powered off), `sudo reboot`
(including how long the hub's recovery and START sync take at boot), and
the Wi-Fi-off check. The 48-hour soak has not started.

## 0. Old evidence kept safe

Before anything changed, a checksum list was made of every file in the 46
existing evidence and check folders in `~` (`plant-monitor-evidence`,
`plant-monitor-live.*`, `plant-monitor-check.*`, `plant-monitor-mutants.*`,
`soak-smoke-*`, `hub-dev`, `review-hub-r1`, `kernel-48bit-investigation`):

```
~/plant-monitor-evidence/manifest-home-20261204-133023.txt
sha256sum exit=0 files=140728 errors=0
```

The Oct 28 `~/plant-monitor/build` was copied to
`~/plant-monitor-build-20261028` before rebuilding (`diff -r`: identical).
The re-check after all tests is in "Evidence re-check" below.

## 1. Update and build (Pi test 1)

`~/plant-monitor` was clean (no local changes, no untracked files) on
cacbf9e; `git pull --ff-only` moved it to c8bb869. Logs:
`~/plant-monitor-checklogs-c8bb869/`.

```
make (build) exit=0
make test exit=0
make asan exit=0
make memcheck exit=0
```

- asan: no sanitizer report; only the known test-only line "reaped 3
  LeakSanitizer tracer stray(s)".
- Valgrind: 110 `ERROR SUMMARY` lines, all `0 errors`.
- `build/storage-dump` kept its Oct 28 timestamp (its sources have not
  changed); its sha256 equals a fresh build's (`87f9bf44…03f3`).

## 2. Supervisor by hand, live sensors (Pi test 2)

Folder `~/plant-monitor-live.systemd-w489oi` (`run/`, `data/`, mode 0700),
the unit's exact children: `hub:last:hb=hub`, `light:hb=light`,
`soil:hb=soil`.

| Check | Result |
|---|---|
| Start | `previous_run state=none`; `child_start` hub, light, soil in that order; `heartbeat_first` after 10.1 ms (light, soil) and 18.0 ms (hub) |
| First readings | light seq 1 (2500 millilux) `accepted` as storage sequence 2; soil seq 1 (814 raw_counts) connected; no `hub_drop` |
| SIGKILL light | `end=crashed`, `restart_scheduled delay_ns=1000000000`, attempt 2, `heartbeat_first` after 2.6 ms |
| SIGKILL soil | same; `heartbeat_first` after 8.6 ms |
| SIGKILL hub | `end=crashed`, restart after 1 s, `store_recovery result=OK valid_records=1 removed_bytes=0 next_sequence=2`, `heartbeat_first` after 10.6 ms |
| SIGTERM supervisor | `child_term` light and soil (`group=first`), both exit 0, then hub (`group=last`) exit 0, `store_close result=OK`, supervisor exit 0, `log_failures=0`; no process left; socket removed |
| `storage-dump` | `records=4 start=2 light=2 bad=0 sequence_breaks=0 result=PASS` |

**Readings lost to the hub SIGKILL (expected, documented):** the hub had
accepted readings that were still in its unsaved batch (`next_sequence=7
buffered=5 stored_through=1`, then one more). 4 light and 2 soil readings
were lost, and the restarted hub reused sequence numbers 2–7 for new
records. docs/design.md says a SIGKILL loses the writer batch and that
"recovery can reuse the numbers of unsaved records". The soak report
showed exactly this: `cross_check` light accepted 6 / stored 2, soil 2 / 0;
`run_without_exit` once for each killed program.

## 3. Heartbeats, live sensors (Pi test 3)

Same folder, supervisor started again: `previous_run state=clean_stop`;
the hub recovered 4 records (`removed_bytes=0`, `next_sequence=5`);
all three `heartbeat_first` within 13.8 ms.

| Check | Result |
|---|---|
| 10 minutes with no hang (13:46:07–13:56:19) | no `child_hung`, `child_exit`, `child_kill`, `heartbeat_malformed`, `heartbeat_partial`, `child_degraded` or `restart_scheduled`; every supervisor heartbeat line `running=3 restarts=0 degraded=0 hangs=0 hb_malformed=0`; 0 readings with `valid=0` or I2C errors |
| `kill -STOP` light (13:56:31) | `child_hung` about 27 s after the STOP (43 s to the new `heartbeat_first`, minus the 15 s kill wait and 1 s backoff): `child_hung deadline_ns=30000000000 valid=64`, `child_term reason=hung`, `child_kill` 15.0 s later, `end=hung`, restart after 1 s, `heartbeat_first` after 4.7 ms |
| `kill -STOP` hub (13:57:23) | **criterion not met as written** (see below). `child_hung` about 25 s after the STOP (36 s total, minus 10 s and 1 s), `valid=69`, `child_kill` 10.0 s later (`:last`), `end=hung`, restart after 1 s, `store_recovery result=OK valid_records=80 removed_bytes=0 next_sequence=81`, `heartbeat_first` after 18.6 ms |
| Captures after the hub restart | light: `hub_disconnect errno=32` (EPIPE), reconnect, source seq 6 accepted; soil: seq 13 `hub_drop reason=connect_failed errno=111`, seq 14 accepted |
| SIGTERM supervisor | ordered stop as in step 2; all exit 0 |
| `storage-dump` | `records=94 start=4 light=78 soil=12 bad=0 sequence_breaks=0 result=PASS` |

**Hub STOP criterion not met as written.** `deploy/systemd/README.md` (Pi
test 3) says readings sent while the hub is stopped are "dropped and
logged (`hub_drop`), not stored". Only soil seq 13 got a `hub_drop`. Five
light readings and one soil reading were lost with **no capture log
line**: one light and one soil reading had been accepted into the hub's
unsaved batch, and four light readings were still in the socket queue,
never read (so never "accepted"). The captures saw those sends succeed;
light logged only `hub_disconnect errno=32` afterwards. docs/design.md
expects this ("unread messages are lost when the hub is stopped"; a
successful send is only "socket-accepted"), so the README criterion
looks wrong rather than the code, but both partners must decide that.
The soak report does count them (`not_stored` by source sequence).
The final report (`report-step3-stopped.txt` in the test folder) counts
light 9 and soil 4 not stored over steps 2 and 3 (light: hub accepted 83,
stored 78, plus 4 never accepted; soil: accepted 15, stored 12, plus seq 13
dropped), and `readings_dropped
sensor=soil count=1`, matching what was done. (`report-step3.txt` beside
it was taken while the supervisor was still running, because a script
error stopped the first SIGTERM from being sent; it was kept, not
replaced.)

**Not tested:** the soil-unplugged DEGRADED check (needs power off).

## 4. The installed service (Pi test 4)

Installed by Michael (sudo) at 14:06:58. `systemd-analyze verify
plant-monitor@plantmonitor.service` on the installed unit (run again
without sudo at 14:30:04, because the install-time output was not
recorded): no messages, exit 0. `/etc/systemd/system/plant-monitor@.service`
is byte-identical to `deploy/systemd/plant-monitor@.service` at c8bb869;
`systemctl enable --now plant-monitor@plantmonitor.service`.

| Check | Result |
|---|---|
| First start (no `/var/lib/plant-monitor` before) | `active (running)`, MainPID is `plant-supervisor` itself, `User=plantmonitor`; `ls -l /var/lib/plant-monitor/run`: `hub.log`, `light.log`, `soil.log`, `supervisor.log`, `supervisor.lock`, `supervisor.state`, all `-rw------- plantmonitor plantmonitor`; `run/`, `data/` and `/var/lib/plant-monitor` `drwx------ plantmonitor plantmonitor`; journal: only Starting/Started |
| After 10.8 min | `heartbeat_first` all three within 15.8 ms; 0 problem events; 0 non-LIVE lines; 0 invalid readings; 0 `hub_drop`; `storage-dump` `records=71 ... result=PASS` |
| `kill -9` supervisor (14:18:13) | **FAILED one criterion: the hub did not exit cleanly** (see the finding below). The rest passed: journal `Main process exited, code=killed, status=9/KILL`, restarted at 14:18:23 (10 s, `NRestarts=1`); `previous_run state=unclean previous_pid=76948`; all four old PIDs gone (no orphans); new `heartbeat_first` within 12.5 ms; `store_recovery result=OK valid_records=81 removed_bytes=0`; `storage-dump` `result=PASS`; no reading from before the kill missing from storage (the soak report run right after listed `not_stored` only for source sequences of the new run, still in the new hub's unsaved batch) |
| `systemctl stop` (Michael, 14:20:33) | `stop_requested signal=15`; light and soil `group=first` exit 0 (`result=STOPPED`), then hub `group=last` exit 0 with `store_close result=OK buffered=0`; supervisor exit 0; `ActiveState=inactive Result=success ExecMainStatus=0`; captures `dropped=0`; `storage-dump` `records=98 bad=0 result=PASS`; no process left |
| `systemctl disable` (Michael) | `disabled` |

### FAILED: systemd SIGKILLs the hub at once after a supervisor crash

`deploy/systemd/README.md` sets the criterion for this check: "after
`kill -9` of the supervisor, the hub's log must show a clean exit, and
`storage-dump` must pass". `storage-dump` passed; the clean exit did not
happen, so the check **failed**. (During the session it was first
reported as "passed, with a finding"; that was wrong and is corrected
here.)
When the supervisor was SIGKILLed, its children got SIGTERM from their
parent-death signal, and the hub logged `stopping reason=signal`. In the
same second the journal shows:

```
Killing process 76954 (plant-hub) with signal SIGKILL.
Killing process 76956 (plant-capture) with signal SIGKILL.
```

This is `KillMode=mixed` cleaning up the unit after its main process
died. The hub never logged `store_close` or `exit`. This time its last
records were already on disk (recovery: 81 valid records, nothing
removed, no reading missing), but in general a supervisor crash can lose
the hub's unsaved batch (up to about 59 s of readings), its socket
queues and partial messages (docs/design.md), like a hub
SIGKILL. The light capture had already exited (`result=STOPPED`). Not
changed here: whether to change the unit, or accept this risk, is for
both partners to decide before the soak.

## Evidence re-check

After all tests and the service stop (14:22:05–14:28:35):

```
sha256sum -c --quiet ~/plant-monitor-evidence/manifest-home-20261204-133023.txt
sha256sum -c exit=0 problems=0
files then=140728 now=140728
```

All 140,728 files in the 46 folders are unchanged, and none were added or
removed. (The file-list comparison printed one "added" and one "missing"
line for the same file in `kernel-48bit-investigation`, a file with spaces
in its name: the comparison split the name at the first space. `sha256sum -c` read the name whole and verified it.) Nothing was
deleted at any point; new files were only written to new paths.

## Where the raw files are (on the Pi)

- `~/plant-monitor-checklogs-c8bb869/` (step 1)
- `~/plant-monitor-live.systemd-w489oi/` (steps 2–3, LIVE; reports
  `report-step2.txt`, `report-step3.txt`, `report-step3-stopped.txt`,
  `report-service-kill9-141836.txt`)
- `/var/lib/plant-monitor/` (step 4, LIVE; the service's test run, to be
  moved aside with "Keeping old evidence before a fresh run" before the
  soak)
- `~/plant-monitor-evidence/manifest-home-20261204-133023.txt`

## Review of this write-up

A fresh-context Claude agent reviewed the write-up read-only (it could not
see the Pi). It found the hub `kill -STOP` labelled a pass although the
README criterion (`hub_drop` for each lost reading) was not met; the
missing `systemd-analyze verify` and `ls -l` output for test 4; the
lost-reading sums not shown; "up to about 59 s" understating a SIGKILL's
loss; and a personal laptop model in a file name. All were corrected
above. It checked the code claims (timeouts, backoff, `KillMode=mixed`,
design.md on SIGKILL and sequence reuse) against the source, found no IP
addresses, boot IDs or emails, and confirmed that existing evidence only
gained lines (`docs/hardware-acceptance.md`) or was not changed. This
does not replace Jesse's review.
