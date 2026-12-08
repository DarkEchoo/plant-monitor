# Read-only Cockpit page for plant-monitor (optional)

A Cockpit page that shows the plant monitor's state without being able to
change it. It is **not part of the product**: the product runs, and must run,
with this absent, stopped or broken, and with networking disconnected.

## Decision: Tailscale-only access (project exception)

**Decision (Jesse and Michael, 2026-12-06; Michael's approval was given to
Jesse, who recorded it):** Cockpit on the Pi is reachable only over the
team's private Tailscale tailnet (and loopback).

**Status: Michael's written confirmation is pending on PR #41.** He will
confirm what he agreed to before this merges. Two questions are open for
the team:
- whether the exception belongs in `CLAUDE.md` itself (it is not edited here);
- whether to show it to the instructor, since it bends a hard constraint.

- This is an **explicit project exception** to the "A future LAN-only
  interface is permitted" wording in `CLAUDE.md`. A tailnet is private, but
  it is not LAN-only: Tailscale's coordination traffic crosses the internet.
- It is the team's design choice. It is **not** a statement that the
  instructor has approved it.
- **Limits of the exception:**
  - No public exposure: no Tailscale Funnel, no `tailscale serve`, no router
    port forwarding, no LAN or wildcard listener.
  - The product unit is unchanged. It keeps `IPAddressDeny=any` and
    `RestrictAddressFamilies=AF_UNIX`, and makes no network calls.
  - The exporter below has no network access at all.

## Design

```
Browser on a tailnet device ─Tailscale─► cockpit.socket (Tailscale IP:9090, 127.0.0.1:9090)
   └ Cockpit session of a personal viewer account (no sudo), group plantview
       └ this page: reads /run/plant-monitor-view/snapshot.json (≤ 600 KiB per read)
                    and the product unit's properties (D-Bus Properties.GetAll)
plant-monitor-view@<user>.service (sandboxed, no login, same user as the product)
   reads  /var/lib/plant-monitor/{run,data} and ~/soak-*  (read-only mounts)
   runs   storage-dump every 5 min (the project's own decoder)
   writes /run/plant-monitor-view/snapshot.json only (RAM, 0640, group plantview)
```

- **Files:**
  - `interface/exporter/plant_monitor_view.py`: the exporter (Python, standard library only).
  - `interface/cockpit/plant-monitor/`: the page (no build step, no npm).
  - `plant-monitor-view@.service`: the exporter's unit.
  - `cockpit-listen.conf.example`: the listen setting.
- **What the page shows:**
  - The supervisor, hub and captures: state, PID, restarts, hangs, degraded state, last exit, and the age of each program's last log line.
  - The latest light and soil readings: value and unit, validity, I2C status, wall time with `clock_trust`, CURRENT/STALE/UNKNOWN, and the storage stage.
  - The fault and recovery timeline, CPU load, memory, disk, uptime, `storage-dump` summaries and soak reports.
  - Bounded logs (at most 1,000 lines), with process and event filters.
- **Rules:**
  - The data label is never guessed. It is LIVE, SIMULATED, MIXED or UNKNOWN from the lines themselves, and a banner appears for SIMULATED or MIXED data.
  - Ages use `mono_ns` only, and only when the boot IDs match. A reading is stale after 2× its interval (20 s for light, 120 s for soil).
  - Ages are measured against the snapshot's clock. If the exporter stops updating (no new snapshot for 15 s, or a read error), no reading is shown as CURRENT: each one becomes STALE or UNKNOWN, and a banner says so.
  - **accepted** means a hub `accepted` line (arrived through the socket). **stored** means a later `store_sync` covers it, after `fdatasync`. `storage-dump` is shown separately.
  - When the product is not running, a banner says the page shows the last completed run. That run's readings show as STALE, or UNKNOWN once the Pi has rebooted (the boot IDs differ).
- **Known gaps:**
  - Per-child heartbeat age is not logged by the supervisor. The page shows the age of each program's last log line instead.
  - If the supervisor is killed without writing `supervisor_exit`, its children still show their last logged state; the systemd unit state in the header is then the reliable signal.
  - The timeline is sorted by `mono_ns`, which is only comparable within one boot.
  - **A hung `storage-dump` cannot be killed.** The sandbox forbids signals, so a dump past its limit is abandoned: its pipes are closed and it stays alive until it exits or the service stops. While one is alive, no new dump starts and the page shows the error, so at most one is left over (it counts against `TasksMax=8`). It is reaped as soon as it ends.
  - The page shows readings as CURRENT only after it has seen the snapshot's `seq` change. When it opens, readings are UNKNOWN for up to one exporter tick (5 s), and become STALE if no change is seen within 15 s.
- **Cost limits:**
  - The exporter polls every 5 s and reads at most 1 MiB per log per tick. On a WSL desktop, catching up a copy of the 29 MB soak logs took 12 ticks and 14 MiB of memory; this has **not** been measured on the Pi yet.
  - It keeps at most 200 lines per log and 50 timeline events. The 512 KiB snapshot cap is enforced by trimming in steps (log lines, then report text, then storage tails).
  - `storage-dump` runs every 5 min on the 8 newest storage files, **in a background thread**, so a slow dump never delays a snapshot (the page shows "running" and the previous result). Each dump has a 30 s limit per file and 60 s per run. It waits for output with `select()`, so a silent hang is caught, and a stop request is noticed within 1 s.
  - The startup heartbeat is logged before the first tick's work, and the first `storage-dump` waits for the second tick. Read, list and `/proc` failures go to the journal when they start, change or clear.
  - Service limits: `Nice=19`, idle I/O class, `CPUQuota=5%`, `MemoryMax=64M`.
  - The page reads only while visible, and skips a tick while a read is still running.

## Why the exporter needs a sandbox (tested)

The exporter runs as the product's user only to read the 0700 folders
without changing the product unit or its permissions. Sharing a user is
**not** a security boundary. A test in WSL (`tests/interface/sandbox_check.sh`,
with `sandbox_probe.py`) ran against a stand-in product. With read-only
mounts alone (an exploratory run before the hardening; that variant is not
kept in the committed script), writes were blocked, but a same-user process
could still:
- `flock` `hub.lock` (the next hub start would fail with `lock_busy`);
- connect to `hub.sock` and deliver a fake reading;
- send `SIGSTOP`/`SIGCONT` to the product.

The Pi's kernel also has no Yama, so a same-user process could write
`/proc/<pid>/mem` there.

The unit's settings block all of these. The key ones are:
- `PrivatePIDs=yes`: product processes do not exist in its PID namespace or `/proc`;
- `SystemCallFilter=~@network-io kill tkill tgkill pidfd_send_signal rt_sigqueueinfo rt_tgsigqueueinfo flock ptrace process_vm_writev process_vm_readv`;
- `ProtectSystem=strict`, `ProtectHome=read-only`, `ReadOnlyPaths=`;
- `PrivateNetwork=yes`;
- `RestrictAddressFamilies=none`: `socket()` fails with EAFNOSUPPORT for every family. It does not cover `socketpair()`, which the syscall filter's `@network-io` blocks.

**Which layer answers.** With both layers in force, `socket()` failed with EPERM in our runs (systemd 259, WSL), which is the syscall filter's `SystemCallErrorNumber=EPERM`. Which errno wins depends on the order systemd installs its seccomp filters, so the check does not rely on it. `RestrictAddressFamilies=` is a second, independent layer, so the sandbox check also runs it on its own, where it must give EAFNOSUPPORT (97). That unit also reports, for information, whether `socketpair()` gets through with that setting alone.

`InaccessiblePaths=` hides the lock files and the socket, as defence in
depth only: a socket created again after the exporter starts would be
visible, and the syscall filter is what enforces the rule. In the probe,
`flock_hub_lock` is blocked by `InaccessiblePaths` (EACCES) and
`flock_any_file` shows the filter itself (EPERM).

## Tests (WSL)

```sh
make interface-test NODE=node.exe     # lint, Python exporter tests, Node page tests
bash tests/interface/sandbox_check.sh # the real exporter + attack probe under the unit's sandbox
```

`sandbox_check.sh` applies the sandbox from **temporary unit files**
generated from `plant-monitor-view@.service`, not from `systemd-run -p`.
Some unit-file syntax is not accepted as a transient property:
`RestrictAddressFamilies=none` was rejected that way by systemd 257 (Pi,
system manager) and 259 (WSL, user manager), with "Failed to set unit
properties: Invalid argument". Loaded from a unit file, the same line works,
and a check must apply exactly what the deployed file says.

Each generated unit is checked with `systemd-analyze verify` (any message
naming it fails the check; messages about unrelated units are shown but not
counted). The three units are installed in `$XDG_RUNTIME_DIR/systemd/user`
(`MODE=user`) or `/run/systemd/system` (`MODE=system`, runtime only), loaded
with one `daemon-reload` of that manager (no other unit is started or
stopped by it; like any reload, it re-reads every unit file), run once, then stopped and removed.

Cleanup also runs on Ctrl-C or SIGTERM, and removes only that run's
`pm-sandbox-check-<pid>-*.service` units and the folders it created. After a
SIGKILL, remove any left-over `pm-sandbox-check-*` unit by hand and run
`daemon-reload`.

`systemctl show` prints `RestrictAddressFamilies=` (empty) both for `none`
and for no restriction, so the check tests the behaviour instead.

`sandbox_check.sh` exits 0 only if:
- `systemd-analyze verify` reports no message naming a generated unit;
- `RestrictAddressFamilies=` on its own blocks AF_UNIX, AF_INET, AF_INET6 and AF_NETLINK with EAFNOSUPPORT;
- every forbidden action is blocked (15 probes, including `socketpair`) and every needed one is allowed;
- the snapshot is valid and `storage-dump` really ran inside the sandbox;
- the stand-in product's files are unchanged and its socket received nothing.

In `MODE=user`, the empty `CapabilityBoundingSet=` and
`AmbientCapabilities=` are listed as **not tested**. A user manager cannot
drop capabilities: such a user unit verifies, then fails to start with
status 218 (CAPABILITIES). `MODE=system` applies every setting and skips
none.

## Install on the Pi (Michael; each step is a change to the Pi)

The product checkout `~/plant-monitor` stays at `v0.1.0` and is never
rebuilt. `plant-monitor@.service`, its permissions and
`/var/lib/plant-monitor` (the soak evidence) are not changed.

1. **Check the sandbox on the Pi first.** This needs sudo and leaves nothing installed. Use the exact `storage-dump` binary the unit will run (`ExecStart=… --storage-dump /home/%i/plant-monitor/build/storage-dump`), so its output format is checked too:
   ```sh
   git clone <repo> ~/plant-monitor-dashboard && cd ~/plant-monitor-dashboard && git checkout <reviewed commit>
   STORAGE_DUMP=/home/<product-user>/plant-monitor/build/storage-dump MODE=system bash tests/interface/sandbox_check.sh
   ```
2. **Listen address before the package.** Stop if Tailscale has no
   address: an empty address would become `ListenStream=:9090`, which listens
   on every interface.
   ```sh
   ( set -e   # a subshell: a failed check stops here without closing the terminal
     ip=$(tailscale ip -4 | head -n1)
     case "$ip" in 100.*) ;; *) echo "no Tailscale IPv4 address; stopping" >&2; exit 1 ;; esac
     sudo mkdir -p /etc/systemd/system/cockpit.socket.d
     sed "s/TAILSCALE_IPV4/$ip/" deploy/cockpit/cockpit-listen.conf.example |
         sudo tee /etc/systemd/system/cockpit.socket.d/listen.conf
     grep -qx "ListenStream=$ip:9090" /etc/systemd/system/cockpit.socket.d/listen.conf
     sudo systemctl daemon-reload )
   ```
3. **Install Cockpit:** `sudo apt install --no-install-recommends cockpit-ws cockpit-bridge cockpit-system`.
   Then `ss -ltn | grep 9090` must show only `127.0.0.1` and the Tailscale IP.
4. **Tailscale admin console:** add a grant so only Michael's and Jesse's identities reach the Pi on `tcp:9090`.
5. **Viewer account and group:**
   ```sh
   sudo groupadd --system plantview
   sudo adduser <viewer>                  # no sudo, not in i2c, gpio or adm
   sudo usermod -aG plantview <viewer>
   ```
   The product's user is **not** used to log in to Cockpit.
6. **Exporter:**
   ```sh
   sudo cp deploy/cockpit/plant-monitor-view@.service /etc/systemd/system/
   sudo systemctl daemon-reload
   sudo systemctl enable --now plant-monitor-view@<product-user>.service
   ```
   Check that `/run/plant-monitor-view/snapshot.json` is `-rw-r----- <product-user> plantview`.
7. **Page, root-owned and read-only.** No home folder permission changes, and the product's user cannot edit the page:
   ```sh
   sudo install -d -m 755 /usr/local/share/cockpit/plant-monitor
   sudo install -m 644 interface/cockpit/plant-monitor/* /usr/local/share/cockpit/plant-monitor/
   ```

**Validate on the Pi:**
- From a tailnet browser, the page shows the completed soak: "not running" banner, both readings STALE, restarts light=1, `storage-dump` 21,127 records with `bad=0`.
- The LAN IP refuses port 9090.
- Stopping the exporter or Cockpit leaves `plant-monitor@` untouched.
- `sha256sum -c` of the soak manifest still passes.

Also measure on the Pi:
- the time from the exporter's `start` line to its first `heartbeat` (must be under 60 s);
- its catch-up time on the soak logs under `CPUQuota=5%`;
- the duration of each `storage-dump` run (`duration_s` in the snapshot);
- that the snapshot `seq` keeps advancing every 5 s while a dump runs;
- its peak memory (`systemctl status`).

During a later, separately authorized fresh run, also compare one hour with
the page open and one hour with it closed: light sample spacing, latency
and `hub_drops` in the soak report should not change.

## Uninstall

```sh
sudo systemctl disable --now plant-monitor-view@<product-user>.service
sudo rm /etc/systemd/system/plant-monitor-view@.service /etc/systemd/system/cockpit.socket.d/listen.conf
sudo rm -r /usr/local/share/cockpit/plant-monitor
```

Optionally also remove the Cockpit packages, the viewer account and the
`plantview` group. The product is untouched either way.
