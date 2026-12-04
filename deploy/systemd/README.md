# plant-monitor systemd service

`plant-monitor@.service` starts `plant-supervisor` at boot, so that the two
capture processes and the hub start again after a reboot. It also restarts
the supervisor itself if it crashes, is killed or exits with a failure.

**Status:** the setup was agreed by Michael on PR #32 (2026-12-03). It has
been checked on Jesse's Ubuntu desktop only
(see "Desktop evidence" below). It is **not installed or tested on the Pi**.
Michael installs and enables it on the Pi, which needs sudo.

## Before installing

- #32 and this PR (#33) must be merged and built on the Pi (#27 → #28 →
  #29 → #31 are already on `main`). #27's recovery is what lets the hub
  start again on its existing log after a reboot.
- The repository must be at `/home/<user>/plant-monitor`, built with `make`.
- `<user>` must be in the `i2c` group (`groups <user>`), so the captures can
  open `/dev/i2c-1` without root.
- Wiring, `i2cdetect` and the hardware acceptance checks must already pass
  (`docs/hardware-acceptance.md`). Power the Pi off before touching wires.

## What it runs

```
plant-supervisor --run-dir /var/lib/plant-monitor/run
  -- hub:last:once  plant-hub --data-dir /var/lib/plant-monitor/data
  -- light  plant-capture --sensor light --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
  -- soil   plant-capture --sensor soil  --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
```

- **Start order: the hub is listed first.** The supervisor starts its
  children in the order given, so the hub is started before the
  captures. `:last` still stops it after both captures.
  - This reduces the start-up race; it does **not** guarantee the hub is
    ready. The hub still has to recover its log and create its socket.
  - A capture reading that finds no socket yet is dropped and logged
    (`hub_drop reason=connect_failed`). There is no queue, by design.
  - Integration testing on the desktop with the captures listed first
    dropped each capture's first reading on every start.
  - Keep this order when editing the unit, e.g. for Pi test 5.

- `/var/lib/plant-monitor/{run,data}` are created by systemd, owned by
  `<user>`, mode 0700. The Pi's `/tmp` is RAM, so nothing is kept there.
- The supervisor's log is `/var/lib/plant-monitor/run/supervisor.log`, and
  each child's log is `/var/lib/plant-monitor/run/<name>.log`. A small
  `sh -c` opens the supervisor's log as `<user>` (after systemd has made
  the folder) and then `exec`s the supervisor, which stays the main
  process. Only an error from `sh` itself goes to the journal.
- Run **one instance** only: the paths are fixed, so a second instance
  would loop on `lock_busy`.
- **`hub:last:once` stays** until hub recovery under the supervisor is
  verified on the Pi (Pi test 2). Michael wants it removed before the
  soak; Pi test 5 below removes it.
- **No `:hb` yet.** Contract v1 (`include/ipc/heartbeat.h`) is agreed.
  `plant-capture` sends heartbeats with `--heartbeat-fd`, tested on the
  desktop only. The hub does not send them yet (Michael's part). Add
  `:hb=light` and `:hb=soil` to the captures after Pi test 3, and
  `:hb=hub` only once the hub sends heartbeats. Until then a stuck child
  is not detected.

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
fake children got SIGTERM at once and exited. **Not yet known:** whether
systemd SIGKILLs a slow child (the hub finishing its writes) before it is
done. Pi test 4 checks this: after `kill -9` of the supervisor, the hub's
log must show a clean exit, and `storage-dump` must pass.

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

## Pi tests needed before the soak

Record the commands, output and times in `docs/hardware-acceptance.md`, and
label every result LIVE (real sensors) or SIMULATED.

1. **Build:** after all merges, `make`, `make test`, `make asan` and
   `make memcheck` pass on the Pi. (The tests set their own signal state,
   so they also pass under `nohup`; see the agent review.)
2. **Supervisor with the real programs** (by hand, before the service):
   - SIGKILL each capture once: each restarts with backoff;
   - with `:once` removed for this test only, SIGKILL the hub once: it
     restarts, recovers its log, and numbering continues;
   - `child_start` shows the hub first (the order given), and the
     captures' first readings are stored, or any dropped one is logged as
     `hub_drop reason=connect_failed` (started first is not ready first);
   - SIGTERM the supervisor: the captures stop first, then the hub, exit 0;
   - `storage-dump` and the soak report agree with what happened.
3. **Heartbeats** (by hand, with `:hb=light` and `:hb=soil` on the
   captures; then `:hb=hub` once the hub sends heartbeats):
   - with both sensors connected: each capture's `heartbeat_first` within
     60 s, then no `child_hung` for at least 10 minutes;
   - `kill -STOP` one capture: `child_hung` within about 30 s, then
     `child_kill reason=hung`, `end=hung`, a restart, and a new
     `heartbeat_first`;
   - unplug the soil sensor with the Pi powered off, then start: soil
     capture logs `child_state state=DEGRADED` and is **not** restarted;
     reconnect it with the Pi off, and it returns to OK;
   - later, the same `kill -STOP` check for the hub.
4. **The service:**
   - `systemd-analyze verify` is clean; install and enable;
   - on a fresh install (no `/var/lib/plant-monitor` yet), the first start
     works and `ls -l /var/lib/plant-monitor/run` shows `supervisor.log`
     owned by `<user>`;
   - `sudo kill -9 <supervisor pid>`: restarted in about 10 s, with
     `previous_run state=unclean`, and no old child left running
     (`ps -ef | grep plant-`). Check `hub.log` for how the old hub ended
     (a clean stop, or killed) and run `storage-dump` on the log;
   - `sudo reboot`: everything starts again, and the hub's recovery line
     says the log was reopened (not refused);
   - `sudo systemctl stop`: ordered stop, unit `inactive`, not `failed`;
   - pull the network cable or disable Wi-Fi: monitoring continues.
5. **Then the soak:** once 2–4 pass, change the unit's hub to
   `hub:last` (no `:once`, as Michael asked), add the `:hb=` roles
   that passed test 3, and `daemon-reload`. The refused-log policy
   (retried with backoff, logged as degraded) is agreed. Start the
   service first, then the recorder with `--expect-supervisor`.

## Heartbeat evidence so far (by kind)

| Kind | What ran | Status |
|---|---|---|
| Fake-child tests (SIMULATED) | `test_supervisor_linux` `test_hb_*` and `test_degraded`: `test-fake-child` sends scripted messages to the real supervisor (healthy, silent, never, malformed, partial, closed pipe, DEGRADED, SIGKILL after an ignored SIGTERM, a stop during a hang). | Desktop: pass |
| Capture sender unit tests (SIMULATED) | `test_capture_hb_pipe`: the sender with scripted writes (EINTR, EAGAIN, EPIPE, EIO, a short write) and a real pipe (full, then closed). `test_capture_args`: `--heartbeat-fd`. | Desktop: pass |
| Real capture code, fake I2C (SIMULATED) | `test_capture` `test_heartbeat_pipe`: the real `capture_run` with scripted I2C, the sender and a real pipe, decoded by the supervisor's reader. `test_supervisor_linux` `test_hb_capture_sim`: the real `plant-capture` main, built with a fake device that always fails (`test-capture-sim`, no `i2c_linux.c`), under the supervisor with `:hb=soil`: valid first heartbeat, DEGRADED without a restart, then `SIGSTOP` → hung → SIGKILL → restarted. | Desktop: pass |
| Real `plant-capture` binary and sensors | Pi test 3. Not possible on the desktop, because it would open `/dev/i2c-N`. | **Pending (Pi)** |
| Hub sender | Michael's part. Not written yet. | **Pending** |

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
