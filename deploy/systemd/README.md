# plant-monitor systemd service

`plant-monitor@.service` starts `plant-supervisor` at boot, so that the two
capture processes and the hub start again after a reboot. It also restarts
the supervisor itself if it crashes, is killed or exits with a failure.

**Status:** the setup was agreed by Michael on PR #32 (2026-12-03). This
is the configuration for the 48-hour soak: every child is started with
`:hb`, and the hub is restarted like the captures (no `:once`). The
service was run on Jesse's Ubuntu desktop with fake children (see
"Desktop evidence" below). On the Pi (systemd 257, Debian 13), only
`systemd-analyze verify` has been run on a copy of the unit: no
messages (`docs/reviews/M4-systemd-soak-pi-results.md`). It was then
installed on the Pi, tested there (Pi tests 2–4, 2026-12-04; see
"Heartbeat evidence so far" below) and ran the 48-hour soak (2026-12-04
to 12-06; `EVALUATION.md`, "Soak"). Michael installs and enables it on
the Pi, which needs sudo.

## Before installing

- `main` must include #33 (capture heartbeats, supervisor) and #34 (hub
  heartbeats), built on the Pi. Storage recovery (#27) is what lets the
  hub start again on its existing log after a restart or a reboot.
- The repository must be at `/home/<user>/plant-monitor`, on the merged
  `main`, built with `make`. Check that the programs the unit runs exist,
  because `systemd-analyze verify` cannot: `ExecStart=` runs `/bin/sh`,
  so verify checks only that.

  ```sh
  ls -l ~/plant-monitor/build/plant-supervisor ~/plant-monitor/build/plant-hub \
        ~/plant-monitor/build/plant-capture ~/plant-monitor/build/plant-soak-recorder
  ```
- `<user>` must be in the `i2c` group (`groups <user>`), so the captures can
  open `/dev/i2c-1` without root.
- Wiring, `i2cdetect` and the hardware acceptance checks must already pass
  (`docs/hardware-acceptance.md`). Power the Pi off before touching wires.

## What it runs

```
plant-supervisor --run-dir /var/lib/plant-monitor/run
  -- hub:last:hb=hub  plant-hub --data-dir /var/lib/plant-monitor/data
  -- light:hb=light   plant-capture --sensor light --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
  -- soil:hb=soil     plant-capture --sensor soil  --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
```

Each `:hb=ROLE` child also gets `--heartbeat-fd 3` from the supervisor,
so the running processes show that extra argument (`ps -ef`). The soak
recorder finds them by program name and `--sensor`, so this does not
affect it.

- **Start order: the hub is listed first.** The supervisor starts its
  children in the order given, so the hub is started before the
  captures. `:last` still stops it after both captures.
  - This reduces the start-up race; it does **not** guarantee the hub is
    ready. The hub still has to recover its log and create its socket.
  - A capture reading that finds no socket yet is dropped and logged
    (`hub_drop reason=connect_failed`). There is no queue, by design.
  - Integration testing on the desktop with the captures listed first
    dropped each capture's first reading on every start.
  - Keep this order whenever the unit is edited.

- `/var/lib/plant-monitor/{run,data}` are created by systemd, owned by
  `<user>`, mode 0700. The Pi's `/tmp` is RAM, so nothing is kept there.
  The two folders are kept apart, and nothing is in both:
  - `run/`: the supervisor's `supervisor.lock`, `supervisor.state` and
    `supervisor.log`, and each child's text log (`hub.log`, `light.log`,
    `soil.log`).
  - `data/`: only the hub's: its storage log files (`*.log`),
    `hub.lock` and `hub.sock`. The hub refuses a folder holding logs of
    the other mode, so SIMULATED runs must use their own folders, never
    these.
- The supervisor's log is `/var/lib/plant-monitor/run/supervisor.log`, and
  each child's log is `/var/lib/plant-monitor/run/<name>.log`. A small
  `sh -c` opens the supervisor's log as `<user>` (after systemd has made
  the folder) and then `exec`s the supervisor, which stays the main
  process. Only an error from `sh` itself goes to the journal.
- Run **one instance** only: the paths are fixed, so a second instance
  would loop on `lock_busy`.
- **Heartbeats (contract v1, `include/ipc/heartbeat.h`).** Every child
  sends one every 10 s. A child with no valid heartbeat within 60 s of
  its start, or within 30 s of the last one, is logged `child_hung`,
  stopped (SIGTERM, then SIGKILL after 15 s, or 10 s for the hub) and
  restarted with backoff. A capture whose sensor fails reports
  `DEGRADED` and is **not** restarted; it retries the sensor itself.
- **The hub is restarted like the captures** (no `:once`, as Michael
  asked). A restarted hub recovers its log, and numbering continues. A
  hub that refuses a damaged log exits 1, leaving the file unchanged.
  It is retried with backoff (up to 60 s apart) and, after 3 failures
  in a row, logged `child_degraded` (the agreed refused-log policy).
  Nothing is stored until a person deals with that log, so check
  `supervisor.log` for `child_degraded name=hub` during the soak.
- **Known risks during the soak:**
  - The hub's first heartbeat comes only after recovery and the START
    sync. These must take less than 60 s at every start, including
    after a reboot with a large log. This has not been measured on the
    Pi yet. `heartbeat_first … after_ns=` in `supervisor.log` shows it.
  - A slow `fdatasync` on the microSD card can get a healthy hub killed
    ("Hub heartbeats and a slow disk" in `docs/design.md`). Check the
    soak's `store_sync` lines for it.

## Why these settings

The supervisor exits 0 only after a requested stop (SIGTERM, SIGINT or
SIGHUP) with every log line written, 1 for any failure (including a busy
lock), and 2 for a usage error (`src/supervisor_main.c`).

| Setting | Reason |
|---|---|
| `Restart=on-failure`, `RestartSec=10s` | Exit 1, a crash or a SIGKILL restarts it after 10 s. A requested stop (exit 0) does not. |
| `StartLimitIntervalSec=0` | It never gives up restarting. Each failure is still logged. |
| `RestartPreventExitStatus=2` | A usage error cannot be fixed by restarting. |
| `KillMode=mixed`, `TimeoutStopSec=45s` | On `systemctl stop`, SIGTERM goes to the supervisor only. It stops the captures (SIGKILL after 15 s), then the hub (SIGKILL after 10 s). Anything left after 45 s is SIGKILLed. |
| `sh -c '… exec plant-supervisor … >>supervisor.log'` | The log file is created by `<user>` (readable without sudo) after `StateDirectory=` exists. With `StandardOutput=append:` systemd would open it as root, possibly before the folder exists. `true >>FILE \|\| exit 1` makes an unwritable log exit 1 (retried), not `sh`'s status 2. |
| `After=local-fs.target`, no network target | It works with networking disconnected. |
| `RestrictAddressFamilies=AF_UNIX`, `IPAddressDeny=any` | No network sockets are possible. The hub socket is AF_UNIX; I2C uses ioctl. |
| `NoNewPrivileges`, `ProtectSystem=strict`, `ProtectHome=read-only`, `PrivateTmp`, `UMask=0077` | It can write only to `/var/lib/plant-monitor`. |
| no `PrivateDevices=` | That setting would hide `/dev/i2c-1`. |

A stop signal sent to the supervisor from outside systemd (e.g. `kill`)
also counts as a requested stop: it exits 0 and is **not** restarted.

**If the supervisor itself crashes or is SIGKILLed,** it cannot stop its
children in order. Each child gets SIGTERM from its parent-death signal,
and systemd also cleans up what is left in the unit. On the desktop the
fake children got SIGTERM at once and exited. Pi test 4 checks this:
after `kill -9` of the supervisor, the hub's log must show how the hub
ended (a clean exit, or `stopping` with no `exit` line if systemd killed
it), the next hub's `store_recovery` must be `result=OK`, and
`storage-dump` must pass. A clean hub exit is **not** required.

**Decision (Michael and Jesse, 2026-12-04): keep `KillMode=mixed` and
accept the risk below.** `KillMode=control-group` would give every
process SIGTERM at once on each normal stop, losing the ordered stop
(captures first, then the hub); `KillMode=process` would leave the old
processes running while systemd starts a new supervisor. A supervisor
crash shows in the next run as `previous_run state=unclean`; revisit the
unit after the soak if one happens.

**Pi result (2026-12-04), under the original criterion (clean hub exit
required): FAILED.** `storage-dump`
passed, but the hub did **not** exit cleanly: it logged `stopping
reason=signal`, and in the same second systemd (`KillMode=mixed`, after
the main process died) sent SIGKILL to `plant-hub` and the soil capture.
No `store_close` or `exit` line. Nothing was lost that time, but a
supervisor crash can lose the hub's unsaved batch (up to about 59 s of
readings), its socket queues and partial messages; the soak report
shows such readings as not stored. Under the criterion above, this
result passes. See
`docs/reviews/M4-systemd-service-pi-results.md`.

## Install (Michael, on the Pi)

```sh
sudo cp ~/plant-monitor/deploy/systemd/plant-monitor@.service /etc/systemd/system/
sudo systemd-analyze verify plant-monitor@$USER.service
sudo systemctl daemon-reload
sudo systemctl enable --now plant-monitor@$USER.service
systemctl status plant-monitor@$USER.service
tail /var/lib/plant-monitor/run/supervisor.log
```

To stop it: `sudo systemctl stop plant-monitor@$USER.service`. To remove it:
`sudo systemctl disable --now plant-monitor@$USER.service`, then delete the
copied file and run `sudo systemctl daemon-reload`.

`systemd-analyze verify` must report nothing for this unit. If the Pi's
systemd rejects a setting, record the exact message before changing it.

## Running a later release (v0.2.0 drop-in)

`plant-monitor-v0.2.0.conf` is a drop-in that overrides only `ExecStart=`, so the service runs `/home/<user>/plant-monitor-v0.2.0/build/*` in place of the evaluated `v0.1.0` build in `/home/<user>/plant-monitor`.
- It was generated from this unit's `ExecStart=`, and only the 4 build paths differ.
- `systemd-analyze verify` passes with it on the desktop (systemd 259). Without its empty `ExecStart=`, verify refuses the unit.
- It is **not installed**, and it is not needed on a Pi whose `~/plant-monitor` is already on `main` (Michael's Pi, since 2026-12-09). The steps, the evidence handling and the rollback are in `deploy/cockpit/README.md`, "Showing soil bands on the Pi", under the alternative for a Pi still on `v0.1.0`.

## Pi tests needed before the soak

Record the commands, output and times in `docs/hardware-acceptance.md`, and
label every result LIVE (real sensors) or SIMULATED.

1. **Build:** after all merges, `make`, `make test`, `make asan` and
   `make memcheck` pass on the Pi. (The tests set their own signal state,
   so they also pass under `nohup`; see the agent review.)
2. **Supervisor with the real programs** (by hand, before the service,
   with the same child arguments as the unit but test `--run-dir` and
   `--data-dir` folders under `~`, never `/var/lib/plant-monitor`):
   - SIGKILL each capture once: each restarts with backoff;
   - SIGKILL the hub once: it restarts, recovers its log, and numbering
     continues;
   - `child_start` shows the hub first (the order given), and the
     captures' first readings are stored, or any dropped one is logged as
     `hub_drop reason=connect_failed` (started first is not ready first);
   - SIGTERM the supervisor: the captures stop first, then the hub, exit 0;
   - `storage-dump` and the soak report agree with what happened.
3. **Heartbeats** (by hand, in the same test folders; every child has
   `:hb`, as in the unit):
   - with both sensors connected: each child's `heartbeat_first` within
     60 s, then no `child_hung` for at least 10 minutes;
   - `kill -STOP` one capture: `child_hung` within about 30 s, then
     `child_kill reason=hung`, `end=hung`, a restart, and a new
     `heartbeat_first`;
   - unplug the soil sensor with the Pi powered off, then start: soil
     capture logs `child_state state=DEGRADED` and is **not** restarted;
     reconnect it with the Pi off, and it returns to OK;
   - the same `kill -STOP` check for the hub: `child_hung name=hub`, a
     SIGKILL after 10 s, a restart that recovers the log, and a new
     `heartbeat_first`. A capture reading whose send or connect fails
     is logged as `hub_drop`. Readings the kernel accepted but the
     stopped or killed hub never stored cannot be seen by the capture
     (there are no acknowledgements, see docs/design.md): the soak
     report counts them as `not_stored` (cause unknown), and they must
     line up with the hub's hang and restart. (Changed 2026-12-04 by
     Michael and Jesse: the earlier wording required a `hub_drop` line
     for every such reading, which the design cannot give.)
4. **The service** (as installed, unchanged):
   - `systemd-analyze verify` is clean; install and enable;
   - on a fresh install (no `/var/lib/plant-monitor` yet), the first start
     works and `ls -l /var/lib/plant-monitor/run` shows `supervisor.log`
     owned by `<user>`;
   - `sudo kill -9 <supervisor pid>`: restarted in about 10 s, with
     `previous_run state=unclean`, and no old child left running
     (`ps -ef | grep plant-`). Check `hub.log` for how the old hub ended
     (a clean stop, or killed) and run `storage-dump` on the log;
   - `sudo reboot`: everything starts again, the hub's recovery line
     says the log was reopened (not refused), and every child's
     `heartbeat_first` arrives within 60 s (record the hub's `after_ns=`);
   - `sudo systemctl stop`: ordered stop, unit `inactive`, not `failed`;
   - pull the network cable or disable Wi-Fi: monitoring continues.
5. **Then the soak:** once 1–4 pass and are recorded, keep the test
   run's folders as evidence and start fresh ("Keeping old evidence
   before a fresh run", then "48-hour soak" below). The unit needs no
   more edits.

## Keeping old evidence before a fresh run

Every earlier run (Pi tests, a failed soak attempt) is evidence. Never
delete it, edit it, or start a hub on it: a hub's recovery can
`ftruncate` a torn record at the end of a storage log. Before a fresh
run, move the old folders aside unchanged, with a checksum list made
first and checked after. Do this on the Pi:

1. **Stop everything that writes.** Stop a running recorder first with
   `kill -TERM <recorder pid>`, so it ends its log cleanly. Then:

   ```sh
   sudo systemctl disable --now plant-monitor@$USER.service
   systemctl is-active plant-monitor@$USER.service   # must print inactive
   pgrep -a plant-                                   # must print nothing
   ```

   `disable` keeps a reboot from starting it again (and recreating the
   folders) before the fresh run. Do not go on while anything is still
   running.
2. **Make a checksum list** of every file, outside the folder. Write
   `STAMP` down: steps 3 and 4 need the same value, and a new SSH
   session must set it again (`STAMP=<the value>`) before going on.

   ```sh
   STAMP=$(date +%Y%m%d-%H%M%S); echo "STAMP=$STAMP"
   mkdir -p ~/plant-monitor-evidence
   cd /var/lib/plant-monitor &&
       find . -type f -exec sha256sum {} + \
           > ~/plant-monitor-evidence/manifest-$STAMP.txt
   wc -l ~/plant-monitor-evidence/manifest-$STAMP.txt
   ```

   `hub.sock` is a socket, not a file, so it is not listed.
3. **Move the folder aside.** This is a rename on the same filesystem, so
   no file is copied or rewritten. Never move it into `/tmp`, which is
   RAM on the Pi:

   ```sh
   cd ~
   test -n "$STAMP" && test ! -e /var/lib/plant-monitor.before-$STAMP &&
       sudo mv /var/lib/plant-monitor /var/lib/plant-monitor.before-$STAMP
   ```

4. **Check that nothing changed.** This must print nothing and exit 0:

   ```sh
   cd /var/lib/plant-monitor.before-$STAMP &&
       sha256sum -c --quiet ~/plant-monitor-evidence/manifest-$STAMP.txt
   echo "exit=$?"
   ```

5. **Write down** `STAMP`, the moved folder's name and the manifest's
   name in `docs/hardware-acceptance.md`, with what that run was.
   Recorder folders (`--out-dir`) need no move: each run makes a new one,
   and the recorder refuses one that exists.

After this, the next start of the service (`sudo systemctl enable --now`,
soak step 4) makes new, empty `run/` and `data/` folders
(`StateDirectory=`). Read old evidence only with tools
that do not write to it: `storage-dump`, `plant-soak-report`, `less`,
`grep`. Never point `plant-hub --data-dir` at a moved folder.

## 48-hour soak

1. Pi tests 1–4 pass and are recorded. Old runs are moved aside
   ("Keeping old evidence before a fresh run"), so `/var/lib/plant-monitor`
   does not exist.
2. Check free space on the SD card (`df -h /var/lib ~`), and write down
   the `git rev-parse HEAD` of `~/plant-monitor`.
3. **Do not rebuild `~/plant-monitor` during the soak.** `make` or
   `make clean` there would replace or remove the programs the unit
   restarts. Avoid heavy work on the Pi during the soak (`make test`,
   `make asan`, `make memcheck`): its CPU and SD-card load can slow the
   hub's `fdatasync` and look like a hub hang. If a check must run, do it
   in a new `mktemp -d ~/plant-monitor-check.<name>-XXXXXX` folder and
   write down when it started and ended.
4. Enable and start the service, then check that every child's
   `heartbeat_first` is in the log:

   ```sh
   sudo systemctl enable --now plant-monitor@$USER.service
   sleep 70
   grep -E 'child_start|heartbeat_first' /var/lib/plant-monitor/run/supervisor.log
   ```

5. Start the recorder, in a new folder under `~` (not `/tmp`), so that it
   keeps running after SSH disconnects:

   ```sh
   OUT=~/soak-$(date +%Y%m%d-%H%M%S)
   nohup ~/plant-monitor/build/plant-soak-recorder --out-dir "$OUT" \
       --expect-supervisor \
       --hub-log /var/lib/plant-monitor/run/hub.log \
       --light-log /var/lib/plant-monitor/run/light.log \
       --soil-log /var/lib/plant-monitor/run/soil.log \
       >"$OUT.stdout" 2>&1 </dev/null &
   echo "recorder pid $!"
   ```

   The recorder is not part of the service. If the Pi reboots during the
   soak, the service starts again, but the recorder must be started by
   hand, in a **new** `--out-dir`. Record the time of the gap.
6. After 48 hours, stop the recorder (`kill -TERM <pid>`) before the
   service, so the recorder sees the service up to the end. Then make the
   report from the recorder log, the three text logs and the storage
   files in `data/`, in sequence order (`plant-soak-report --help`). Keep
   the folders as they are: move them aside as above only before the
   next run.

## Heartbeat evidence so far (by kind)

| Kind | What ran | Status |
|---|---|---|
| Fake-child tests (SIMULATED) | `test_supervisor_linux` `test_hb_*` and `test_degraded`: `test-fake-child` sends scripted messages to the real supervisor (healthy, silent, never, malformed, partial, closed pipe, DEGRADED, SIGKILL after an ignored SIGTERM, a stop during a hang). | Desktop: pass |
| Capture sender unit tests (SIMULATED) | `test_capture_hb_pipe`: the sender with scripted writes (EINTR, EAGAIN, EPIPE, EIO, a short write) and a real pipe (full, then closed). `test_capture_args`: `--heartbeat-fd`. | Desktop: pass |
| Real capture code, fake I2C (SIMULATED) | `test_capture` `test_heartbeat_pipe`: the real `capture_run` with scripted I2C, the sender and a real pipe, decoded by the supervisor's reader. `test_supervisor_linux` `test_hb_capture_sim`: the real `plant-capture` main, built with a fake device that always fails (`test-capture-sim`, no `i2c_linux.c`), under the supervisor with `:hb=soil`: valid first heartbeat, DEGRADED without a restart, then `SIGSTOP` → hung → SIGKILL → restarted. | Desktop: pass |
| Real `plant-capture` binary and sensors (LIVE) | Pi test 3 (2026-12-04): `heartbeat_first` within 60 s, 10 min with no hang, `kill -STOP` light: hung, SIGKILL after 15 s, restarted (`docs/reviews/M4-systemd-service-pi-results.md`). The soil-unplugged DEGRADED check is not done yet (needs power off; still listed as not tested in `EVALUATION.md`, section 6). | Pi: pass, except DEGRADED **pending** |
| Hub sender (SIMULATED) | #34: `test_hub_linux` and the hub tests, plus a 75 s run of `plant-hub --simulated` under the supervisor as `hub:last:once:hb=hub`: first heartbeat after 13.5 ms, 8 valid, no hang, clean stop (`docs/reviews/M4-hub-heartbeat-pi-results.md`). | Pi: pass |
| Hub under the supervisor without `:once`, real sensors (LIVE) | Pi tests 2–4 (2026-12-04): SIGKILL and `kill -STOP` of the hub: restarted, log recovered, numbering continued; the installed service restarted after `kill -9` of the supervisor, but the hub was SIGKILLed by systemd instead of exiting cleanly (see above). Reboot and Wi-Fi-off ran later on 2026-12-04 (`docs/reviews/M4-systemd-reboot-wifi-pi-results.md`; `EVALUATION.md`, section 4). | Pi: pass under the criteria as changed on 2026-12-04 (the two original criteria not met are recorded in the results file); reboot and Wi-Fi-off: pass |

## Desktop evidence (SIMULATED, Ubuntu desktop, systemd 259, 2026-12-03)

These checks do not show the unit works on the Pi, which may run an older
systemd.

- `systemd-analyze verify` on a copy whose `/home/%i/plant-monitor` was
  replaced with a path to a local build: no messages for this unit. On the
  unchanged template, the only message was the missing Pi binary path.
- A test unit under `systemd --user`, **generated from this file**. Only
  these changes were made:
  - the paths moved to a test state folder;
  - the three programs replaced by `test-fake-child` (no I2C, sensors,
    hub or storage);
  - `--simulated` added;
  - `User=`, `[Install]` and the sandboxing lines dropped, because a user
    manager cannot apply them.

  So the `sh -c … exec` line, `StateDirectory=` and the restart and stop
  settings were exercised as written. Results:
  - **first start, with the state folder absent:** the folders were
    created 0700 and `supervisor.log` 0600, all owned by the user; the
    main process was the supervisor itself;
  - **`kill -9` of the supervisor:** restarted after 10.2 s,
    `previous_run state=unclean`, no old child still running (each got
    SIGTERM and exited);
  - **`systemctl --user stop`:** the first-group children stopped
    first, then the `:last` one; supervisor exit 0; unit `inactive`,
    `Result=success`;
  - **a usage error (exit 2):** unit `failed`, `NRestarts=0` after 13 s.
- **Not exercised:** `User=`, the sandboxing lines, root-owned
  `/var/lib`, and systemd 252.
