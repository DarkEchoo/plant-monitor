# M4: reboot and Wi-Fi-off tests of the installed service (Pi)

Date of the tests: 2026-12-04, 15:43–16:20 CST. Raspberry Pi 3 B+
(`plant-monitor`), kernel `6.18.50-plantmonitor-va48`, systemd 257. Service
`plant-monitor@plantmonitor.service` with live sensors (BH1750 at 0x23,
STEMMA soil at 0x36, bus 1). All data here is **LIVE**: every line of
every log checked starts with `LIVE`, and `storage-dump` reports
`simulated_records=0`.

This file was written on 2026-12-07 from the evidence kept on the Pi.
The tests ran on Dec 4 between Pi test 4
([`M4-systemd-service-pi-results.md`](M4-systemd-service-pi-results.md))
and the 48-hour soak. Every line below is copied from that evidence; no
number was measured again.

**Code:** the binaries in `~/plant-monitor/build` are dated 2026-12-04
13:36, built from `c8bb869`. The checkout was fast-forwarded to `c38b096`
(`v0.1.0`) at 15:29 without a rebuild, but
`git diff c8bb869 c38b096 -- src include Makefile` is empty (only
`deploy/systemd/README.md` changed), so the running code is the `v0.1.0`
code.

**Result:** both checks in `deploy/systemd/README.md` (Pi test 4) hold:

- **`sudo reboot`:** everything started again, the hub's recovery reopened
  the log (`result=OK`, not refused), and every child's `heartbeat_first`
  arrived within 60 s (hub `after_ns=58346562`, which is 58.3 ms).
- **Wi-Fi disabled for 5 minutes:** monitoring continued with no lost,
  late or invalid reading.

Each test ran **once**. A reboot with networking off (when the clock
stays untrusted) was not tested.

## Evidence and checksums

| What | Where on the Pi | Checksum list | Result (re-checked 2026-12-07) |
|---|---|---|---|
| Journal extracts, boot IDs, boot time, `storage-dump` | `~/plant-monitor-evidence/systemd-reboot-wifi-20261204/` | `SHA256SUMS` in that folder (`a544129781bb…0757f`) | `sha256sum -c`: 8/8 OK |
| Its `NOTE.txt` | same folder | `NOTE.txt.sha256` (`d92da6ced93c…630ea`) | OK |
| The run's `run/*.log`, `supervisor.state` and `data/` | `/var/lib/plant-monitor.before-20261204-162013/` | `~/plant-monitor-evidence/manifest-20261204-162013.txt` (`4313b77b74b1…cb375`) | `sha256sum -c`: 8/8 OK |

Read-only copies of all three sit in the M5 evaluation evidence bundle
(not in git), where they also verify 8/8, 1/1 and 8/8.

**Known gap:** the Pi has no persistent journal, so the journal of the
boot *before* the reboot was lost (`journal-service-boot-before-reboot.txt`
is empty; `NOTE.txt` explains why). The shutdown side is therefore
shown by `supervisor.log` alone. The command that started the reboot is
not in the evidence.

## 1. Reboot

Boot IDs (`boot.txt`): before `50cc84be-79de-456c-b433-0b805bb12437`,
after `3e976986-3435-4727-9f3b-84d7a7cb484c`; boot at 2026-12-04 15:45:29.
`systemd-analyze`: `Startup finished in 4.595s (kernel) + 36.193s
(userspace) = 40.788s`.

**Ordered stop at shutdown** (`run/supervisor.log`, old boot):

```
event=stop_requested mono_ns=365222591001207 signal=15
event=child_exit mono_ns=365222592568533 name=light pid=77905 exit_status=0 ... end=stopped stop_requested=1
event=child_exit mono_ns=365222593814195 name=soil pid=77906 exit_status=0 ... end=stopped stop_requested=1
event=child_exit mono_ns=365222674880387 name=hub pid=77904 exit_status=0 ... end=stopped stop_requested=1
event=supervisor_exit mono_ns=365222704540303 status=0 log_failures=0
```

The captures were stopped first (`child_term ... group=first`) and the hub
last (`group=last`). The hub closed its store cleanly before exiting
(`run/hub.log`):

```
event=store_close mono_ns=365222674201281 result=OK first_sequence=9 last_sequence=13 records=5 stored_through=13
event=exit mono_ns=365222674201281 status=0
```

The whole stop took 113.5 ms (stop request to `supervisor_exit`).

**Start after boot** (journal: `Started plant-monitor@plantmonitor.service`
at 15:45:35):

```
event=supervisor_start mono_ns=17667363534 pid=620 boot_id=3e976986-3435-4727-9f3b-84d7a7cb484c ...
event=previous_run mono_ns=17695766503 state=clean_stop previous_pid=77899 previous_boot_id=50cc84be-79de-456c-b433-0b805bb12437
proc=hub event=store_recovery mono_ns=17840583691 file=plant-0000000000000001.log result=OK ... size_bytes=624 valid_records=13 skipped_records=0 ... removed_bytes=0 last_valid_sequence=13 next_sequence=14
event=heartbeat_first mono_ns=17837229576 name=soil pid=676 state=OK after_ns=36238646
event=heartbeat_first mono_ns=17838118482 name=light pid=674 state=OK after_ns=37132240
event=heartbeat_first mono_ns=17859330513 name=hub pid=673 state=OK after_ns=58346562
```

- The supervisor recognized the clean stop from the old boot.
- Hub recovery took 24.3 ms after `hub_start` (`mono_ns=17816299368`) on a
  13-record log. This does **not** measure recovery on a large log, which
  `deploy/systemd/README.md` lists as a known risk.
- First heartbeats: soil 36.2 ms, light 37.1 ms, hub 58.3 ms, all well
  inside 60 s. Numbering continued at sequence 14.

**Readings across the reboot** (`run/light.log`, `run/soil.log`, wall
clock): light 15:45:07 → 15:45:35, soil 15:44:36 → 15:45:35. Nothing was
read while the Pi was down, and nothing was stored for that time.

**Clock:** `systemd-timesyncd` first synced at 15:46:13.83 (`Initial clock
synchronization`). Until then the captures marked their readings
`clock_trust=UNTRUSTED`: 3 light and 1 soil readings. In the storage file
(`storage-dump-160245.txt`), exactly 5 records have `clock_untrusted=1`:
the START record (sequence 14) and those 4 readings (15–18). The START
record before the reboot (sequence 1) has `clock_untrusted=0`.

**Storage check** at 16:02:45, after the reboot and the Wi-Fi test:

```
LIVE summary records=126 simulated_records=0 start=2 light=106 light_valid=106 soil=18 soil_valid=18 bad=0 sequence_breaks=0 partial_tail_bytes=0 result=PASS
```

## 2. Wi-Fi off for 5 minutes (same boot)

The radio was switched off by a transient unit, so it would come back even
if SSH was lost. A backup timer was set first
(`journal-wifi-test-units.txt`):

```
15:50:04 COMMAND=/usr/bin/systemd-run --unit=plant-wifi-backup --on-active=420 /usr/bin/nmcli radio wifi on
15:50:32 COMMAND=/usr/bin/systemd-run --unit=plant-wifi-test /bin/sh -c 'trap "/usr/bin/nmcli radio wifi on" EXIT; /usr/bin/nmcli radio wifi off; sleep 300'
15:55:33 plant-wifi-test.service: Deactivated successfully.
15:57:06 Started plant-wifi-backup.service (radio already on)
```

NetworkManager (`journal-networkmanager-wifi-off.txt`):

```
15:50:33 [1796421033.3651] device (wlan0): state change: activated -> unavailable
15:55:33 [1796421333.6165] manager: rfkill: Wi-Fi hardware radio set enabled
15:55:39 [1796421339.2993] device (wlan0): state change: secondaries -> activated
```

Wi-Fi was off from 15:50:33.4 to 15:55:33.6 and reconnected 5.7 s after
the radio came back.

**Readings from 15:50:33 to 15:55:33** (by `wall_ns`, from
`run/light.log` and `run/soil.log`):

| Sensor | Readings | Valid | Clock | Spacing, min–max |
|---|---|---|---|---|
| light | 30 | 30 | all `TRUSTED` | 9.999850–10.000494 s |
| soil | 5 | 5 | all `TRUSTED` | 59.999934–60.000030 s |

The product has no network dependency, so there was nothing to recover.
Over the whole run, the logs contain only routine event kinds, with no
error, drop or gap events:

- hub: `accepted`, `advice`, `heartbeat`, `store_sync`, and the start and
  stop lines;
- captures: `sample`, `heartbeat`, `hub_counts`, and the connect and exit
  lines.

## 3. End of the run

The service was stopped at about 16:20, and the folder was kept as
`/var/lib/plant-monitor.before-20261204-162013` before the soak started
fresh.

- The stop was clean again: every child had `exit_status=0`, and the
  supervisor `status=0`.
- The last heartbeat before the stop showed `restarts=0 degraded=0
  hangs=0`.
- The hub's `final_counts`:
  - light: `light_received=207 light_accepted=207 light_rejected=0`;
  - soil: `soil_received=35 soil_accepted=35`;
  - `stored_through=256`.

## Not covered

- Soil-sensor unplug (DEGRADED): still deferred.
- Recovery and START sync time on a large log after a reboot: only a
  13-record log was recovered here.
- A reboot with Wi-Fi off, which would leave the clock untrusted for the
  whole run: not tested.
- Each test ran once.
