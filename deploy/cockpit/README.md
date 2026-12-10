# Read-only Cockpit page for plant-monitor (optional)

A Cockpit page that shows the plant monitor's state without being able to
change it. It is **not part of the product**: the product runs, and must run,
with this absent, stopped or broken, and with networking disconnected.

## Decision: access over Tailscale and the local network

**Decision (team agreement; Michael confirmed it in writing in his
re-review of PR #41, 2026-12-08 UTC):** Tailscale is allowed **only** for
optional remote access to the read-only Cockpit dashboard. Cockpit on the Pi
is reachable over the team's private Tailscale tailnet and loopback, and
(since the local-network decision below) the Pi's private LAN address.
The sensors, hub, storage and supervisor remain fully functional offline,
with no network dependency. This is a team agreement, **not** instructor
approval. The same limited exception is recorded in `CLAUDE.md` and
`docs/design.md`.

**Local-network access (Jesse's decision, 2026-12-08; Michael confirmed it in
writing on PR #41, 2026-12-09 UTC: "I'm good with both local Wi-Fi and
optional Tailscale access as long as the plant monitor works offline"):** the
Pi is on Michael's local network, so Cockpit also listens on the Pi's own
private LAN address (`cockpit-listen-lan.conf.example`, installed as
`zz-lan.conf`). Any device on that LAN can reach the Cockpit login page; there
is no router port forwarding and no internet exposure. `CLAUDE.md` already
permits a LAN-only interface, so this is not part of the Tailscale exception.
Because the whole LAN can reach the login page, the product account
(`plantmonitor`) is listed in `/etc/cockpit/disallowed-users`: only the
read-only viewer account can log in to Cockpit. SSH access is not changed by
this.

- This is an **explicit project exception** to the "A future LAN-only
  interface is permitted" wording in `CLAUDE.md`. A tailnet is private, but
  it is not LAN-only: Tailscale's coordination traffic crosses the internet.
- It is the team's design choice. It is **not** a statement that the
  instructor has approved it.
- **Limits of the exception:**
  - No public exposure: no Tailscale Funnel, no `tailscale serve`, no router
    port forwarding, no wildcard listener. Cockpit listens on exactly three
    addresses: `127.0.0.1`, the Pi's Tailscale address and (optionally) the
    Pi's private LAN address.
  - The product unit is unchanged. It keeps `IPAddressDeny=any` and
    `RestrictAddressFamilies=AF_UNIX`, and makes no network calls.
  - The exporter below has no network access at all.

## Design

```
Browser on a tailnet device ─Tailscale─► cockpit.socket (Tailscale IP:9090, 127.0.0.1:9090,
Browser on the Pi's LAN ───────────────►                  optional private LAN IP:9090)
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
  - `cockpit-listen.conf.example`: the listen setting (loopback and Tailscale).
  - `cockpit-listen-lan.conf.example`: the optional local-network listener (`zz-lan.conf`; the name must sort after `listen.conf`).
- **What the page shows:**
  - The supervisor, hub and captures: state, PID, restarts, hangs, degraded state, last exit, and the age of each program's last log line.
  - The latest light and soil readings: value and unit, validity, I2C status, wall time with `clock_trust`, CURRENT/STALE/UNKNOWN, and the storage stage.
  - The fault and recovery timeline, CPU load, memory, disk, uptime, `storage-dump` summaries and soak reports.
  - Bounded logs (at most 1,000 lines), with process and event filters.
- **Rules:**
  - The data label is never guessed. It is LIVE, SIMULATED, MIXED or UNKNOWN from the lines themselves, and a banner appears for SIMULATED or MIXED data.
  - Ages use `mono_ns` only, and only when the boot IDs match. A reading is stale after 2× its interval (20 s for light, 120 s for soil).
  - Ages are measured against the snapshot's clock. If the exporter stops updating (no new snapshot for 15 s, or a read error), no reading is shown as CURRENT: each one becomes STALE or UNKNOWN, and a banner says so.
  - **Process rows** come from the supervisor log, so they are history: while that log is still being replayed after an exporter start they show "catching up (log so far: …)". When the product unit is inactive, failed or waiting to restart after a crash, a live log state (running, starting, degraded, hung) shows as "not running"; while the exporter is not current, it shows as "unknown".
  - If the snapshot file is missing (the exporter is stopped: systemd removes its runtime directory), the page says the exporter is not running instead of "checking".
  - **accepted** means a hub `accepted` line (arrived through the socket). **stored** means a later `store_sync` covers it, after `fdatasync`. `storage-dump` is shown separately.
  - When the product is not running, a banner says the page shows the last completed run. That run's readings show as STALE: by age within the same boot, or "from an earlier boot" once the Pi has rebooted (the boot IDs differ). They are UNKNOWN only when their time or boot cannot be determined.
- **Known gaps:**
  - Per-child heartbeat age is not logged by the supervisor. The page shows the age of each program's last log line instead.
  - If the supervisor is killed without writing `supervisor_exit`, its children still show their last logged state; the systemd unit state in the header is then the reliable signal.
  - The timeline is sorted by `mono_ns`, which is only comparable within one boot.
  - The page does not yet show `storage.deferred_for_catch_up`; while a dump waits for catch-up it says "storage-dump has not finished a run yet". The flag is in the snapshot JSON. (Left for a later change so the page installed for the Pi retest stays identical.)
  - **A hung `storage-dump` cannot be killed.** The sandbox forbids signals, so a dump past its limit is abandoned: its pipes are closed and it stays alive until it exits or the service stops. While one is alive, no new dump starts and the page shows the error, so at most one is left over (it counts against `TasksMax=8`). It is reaped as soon as it ends.
  - The page shows readings as CURRENT only after it has seen the snapshot's `seq` change. When it opens, readings are UNKNOWN for up to one exporter tick (5 s), and become STALE if no change is seen within 15 s.
- **Cost limits:**
  - The exporter polls every 5 s. Each tick reads at most 1 MiB per log **and** stops reading after 2 s of wall time (`TICK_WORK_BUDGET_S`), after at least one 64 KiB chunk per log; the starting log rotates each tick. Under `CPUQuota=5%` each CPU millisecond costs about 20 ms of wall time, so a byte limit alone let one catch-up tick outlast the page's 15 s staleness limit on a slower CPU (the failed Pi timing run at `416f1b6`). With the time bound, a snapshot is still written every tick and catch-up just takes more ticks.
  - **No `storage-dump` starts while any log is catching up**, so the two never share the CPU quota (`--once`, used by tests, is the exception). The snapshot shows this as `storage.deferred_for_catch_up`. A missing or unreadable log does not count as catching up, so it cannot hold dumps back.
  - **On the Pi:** the 900 s retest of `d374039`, which fails on a `storage-dump` error in any snapshot, passed (`pm-pr41-retest-20261207-223415.txt`, read in review round 15):
    - catch-up: 542.4 s; first heartbeat 0.096 s after start;
    - longest snapshot gap: 8.1 s (the check's limit is 15 s); 878 snapshots with no `storage-dump` error;
    - two dump runs were seen; the last result was 1 file, 21,127 records, exit 0, 18.8 s.

    The dump's CPU counts against the 5% quota (30 s allows about 1.5 s of CPU), so it stays the tightest part: on the desktop, in one of two side-by-side emulations, both copies hit the 30 s limit.
  - It keeps at most 200 lines per log and 50 timeline events. The 512 KiB snapshot cap is enforced by trimming in steps (log lines, then report text, then storage tails).
  - `storage-dump` runs every 5 min on the 8 newest storage files, **in a background thread**, so a slow dump never delays a snapshot (the page shows "running" and the previous result). Each dump has a 30 s limit per file and 60 s per run. It waits for output with `select()`, so a silent hang is caught, and a stop request is noticed within 1 s.
  - The startup heartbeat is logged before the first tick's work, and the first `storage-dump` waits for the second tick and for catch-up to finish. Read, list and `/proc` failures go to the journal when they start, change or clear.
  - Service limits: `Nice=19`, idle I/O class, `CPUQuota=5%`, `MemoryMax=64M`, `TasksMax=8`.
  - **`MemoryMax=64M` is not enforced on the project Pi.** Its kernel boots with `cgroup_disable=memory`, so the memory controller is off: systemd cannot apply `MemoryMax=` and has no `MemoryPeak`. The line stays because it applies wherever the controller is on. On this Pi memory is **measured, not contained**:
    - each heartbeat, and a `dump_done` line after every dump, logs `maxrss_kib` (the exporter's own peak RSS, from `getrusage`) and `child_maxrss_kib` (the largest finished `storage-dump`). The child figure is an **upper bound**: Linux records the forked copy of the exporter before `exec`, so it is at least the exporter's own size;
    - on the project Pi, the `d374039` retest measured an upper bound of 32.8 MiB against the 64 MiB budget, which is NOT enforced (memory controller off). The bound is the main process's `VmHWM` of 16,952 KiB plus a dump's `child_maxrss_kib` of 16,592 KiB. The main process's `VmData` was 20,124 KiB;
    - `tools/pi_timing_check.py` samples `VmHWM`, `VmPeak` and `VmData` of the main process from `/proc/<pid>/status`, adds the child bound, compares the sum with the 64 MiB budget, and says whether that budget is enforced. The sum counts the exporter twice, so it errs high. RSS does not include page cache, which `MemoryMax=` would count, so the two "64 MiB" figures are not the same measure. If no dump has finished, memory is NOT MEASURED.
  - **Proposed containment without changing the kernel or rebooting** (not applied; the `VmData` measured in the retest, above, is the first input): a per-process data limit, `LimitDATA=` (`RLIMIT_DATA`, enforced by the kernel without cgroups and inherited by `storage-dump`), set from the Pi's measured `VmData` with a margin. `LimitAS=` is unsuitable: on the desktop the exporter's virtual size (`VmPeak`, mostly thread stacks) was about 160 MiB while its resident peak was about 20 MiB. The exporter's own structures stay bounded by the caps above either way.
  - The page reads only while visible, and skips a tick while a read is still running.

## Readable sensor values (page only)

The "Latest readings" card keeps the measured values (lux with the stored
millilux and the BH1750 raw count; soil raw counts), validity, Pi wall
time, clock trust and freshness. It adds plain-language descriptions:

**Light bands** (`LIGHT_BANDS` in `interface/cockpit/plant-monitor/parse.js`;
change the table there and here, through a reviewed PR). Each band runs from
its lower edge up to the next band's edge. They follow the reference
illuminance table in Wikipedia's "Lux" article (citing Schlyter, NOAO,
OSHA 1926.56 and EN 12464), one band per factor of ten:

| Label | Range | Reference values in the range |
|---|---|---|
| very dim | under 10 lx | dark limit of civil twilight 3.4 lx |
| dim | 10 to under 100 lx | public areas 20–50, living room 50, hallway 80 |
| moderate | 100 to under 1,000 lx | very dark overcast day 100, office lighting 320–500 |
| bright | 1,000 to under 10,000 lx | overcast day 1,000 |
| very bright | 10,000 lx and up | full daylight 10,000–25,000, direct sun 32,000+ |

- At the driver's maximum (raw 65535, 54,612.5 lx; `PLANT_LIGHT_SATURATED_MLX`), the label is "very bright (at the sensor's limit)".
- The bands **describe illumination only**. They do not say whether a particular plant gets enough light; that needs the plant's light target in the hub analysis, which is still unset.
- Lux uses the datasheet's typical factor (about ±20%, no reference meter), so a reading near a band edge could belong to either band.

**Soil: moisture percentage.** The earlier agreement to show no percentage
until the sensor is calibrated is **superseded** by PR #44 (merged
2026-12-09 UTC). The hub now writes a **provisional estimate** on its advice line:
`soil_moisture_estimate_pct`, `soil_moisture_band`,
`soil_moisture_refs=provisional` and `soil_moisture_note`. It comes from
team-chosen ends (300 raw counts = 0%, 1000 = 100%) that are not a
calibration (`docs/design.md`, "Moisture estimate").

**Soil band (#51, merged 2026-12-09; the follow-up planned on #41).**
- **What the page shows.**
  - The page shows the hub's own `soil_moisture_band` (`VERY_DRY`, `NEEDS_WATER`, `GETTING_DRY`, `HEALTHY_DAMP`, `MOIST`, `VERY_WET`) beside the hub's raw median.
  - The band is always labelled "provisional reference band, not a calibration of this soil". `soil_moisture_refs=measured` would describe only the percentage's ends, not the band limits, so it does not change this label.
  - The band appears in the soil row (with a valid soil reading) and in the hub-analysis notes, so it still shows when the latest soil capture failed.
  - The band names are the hub's own. `NEEDS_WATER` and `HEALTHY_DAMP` sound like advice and a health verdict, but they are neither; they are flagged for Michael in the evidence review.
  - It carries the advice line's data label and freshness, so a SIMULATED, STALE or earlier-boot band is marked as such.
- **What the page never does.**
  - It never chooses a band from counts.
  - It does not show `soil_moisture_estimate_pct`: the goal is a text label, not a percentage.
  - A name outside that list is shown as unreadable, and a hub that writes no band (the Pi's `v0.1.0`) shows "not reported by this hub version".
- **The band is not a watering instruction.** Only the hub's `WATER` advice code is.
- **The bands are not externally validated.** `docs/reviews/M5-soil-band-external-evidence.md` checked published measurements of this sensor. They support a probe-in-air reading (about 320–360) and a high end near the sensor's limit (an arithmetic bound of 1023 in current firmware source; about 1015 measured on older or unknown firmware), but none of the interior band edges.
- **On the Pi:** the #51 page was installed and checked on 2026-12-09 ("Showing soil bands on the Pi" below; `docs/reviews/M5-soil-band-pi-results.md`). It showed `hub soil band: MOIST` as `LIVE, CURRENT`. A `v0.1.0` hub writes no band fields.

`soil_relative_moisture_pct` stays reserved for a measured calibration, and
#44 deliberately does not write it. The page never computes a percentage. It shows
one only when the hub's analysis writes `soil_relative_moisture_pct=<0-100>`
on its advice line, from measured dry and wet references. That field does not
exist yet. Until it does, the page shows **"Calibration needed (no measured dry
and wet soil references)"**. The value would be a *relative* moisture, not
volumetric water content.

- **Why the current references are not enough** (`docs/reviews/M4-sensor-calibration-results.md`):
  - air, 322 counts, is "not a moisture point";
  - moist, about 850, is "not proven to be wet or saturated";
  - no dry-soil reading exists.
  
  The 48-hour soak's 3,018 valid soil readings (806–951, median 866; computed by the agent from the soak's `soil.log`, a read-only copy of the evidence) would come out at about 103% on an air-to-moist scale.
- **Measurements Michael needs** (same method and evidence rules as on December 3):
  1. **Dry reference:**
     - the same potting mix, fully dried and packed into a cup to about the pot's density;
     - the probe at the pot's depth;
     - a 20-reading `sensor-diag` burst, repeated after 3 reinsertions;
     - the median recorded.
  2. **Wet reference:**
     - the same mix, watered until water drains out, then left for about 30 minutes;
     - the same bursts and reinsertions.
  3. **Separation:** wet − dry should be well above the single-reading spread in soil (SD about 30 counts), for example at least 10 times it. Otherwise a percentage mostly shows noise.
  4. **Records:** date, mix, depth, temperature, the evidence files and a manifest. Note the unresolved soil firmware range.
- **The calculation belongs in the hub's analysis** (`src/analysis/`), so light and soil keep one analysis pipeline. The page only displays the result.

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

## Pre-merge validation on the Pi (isolated PR deployment)

Michael requires the browser and timing checks **before** #41 merges. They
run from the PR's exact commit, isolated from the product:
- **Product untouched:** the product checkout `~/plant-monitor` stays at
  `v0.1.0` and is never rebuilt. `plant-monitor@.service`, its permissions
  and `/var/lib/plant-monitor` (the soak evidence) are not changed, and the
  product is not started: the page shows the completed soak as STALE.
- **Separate checkout:** the PR is a local clone at `~/plant-monitor-dashboard`
  (the path the unit runs from), detached at the PR commit.
- **Runtime-only exporter unit:** it goes in `/run/systemd/system`, is
  started but **not enabled**, and is gone after a reboot.
- **No atime changes:** the exporter sees the product folders through
  read-only mounts (`ReadOnlyPaths=`, `ProtectHome=read-only`), where the
  kernel does not update access times. Step 0 records them and step 10
  compares them first, before anything else reads the soak files.
- **What stays on the Pi:** the Cockpit packages, the listen drop-in, the
  optional LAN drop-in (`zz-lan.conf`) with the product account in
  `/etc/cockpit/disallowed-users`, the `plantview` group, the viewer account,
  the page folder and the Tailscale grant. They are needed after the merge too. "Roll back" below removes the
  PR-specific parts.

Each numbered step is a change to the Pi unless it says read-only.

0. **Checkout and access times** (read-only for the product). Put the
   PR checkout on the exact commit under test; every later step runs in it.
   Then record the access times, kept outside Git:
   ```sh
   cd ~/plant-monitor-dashboard && git fetch origin pull/41/head &&
     git checkout --detach <commit under test> && git rev-parse HEAD && git status --porcelain | wc -l
   find /var/lib/plant-monitor ~/soak-20261204-173359* -printf '%A@ %p\n' | sort > ~/pm-atime-before-pr41.txt
   ```
   If `~/plant-monitor-dashboard` does not exist yet, create it first as a
   local clone of the earlier check-out (no network): `git clone ~/pm-pr41-check ~/plant-monitor-dashboard`,
   then `git -C ~/plant-monitor-dashboard remote set-url origin https://github.com/DarkEchoo/plant-monitor.git`.

1. **Sandbox check** (done at `6cef52f`; rerun on the commit under test if the
   exporter or the unit changed since):
   ```sh
   STORAGE_DUMP=/home/<product-user>/plant-monitor/build/storage-dump MODE=system bash tests/interface/sandbox_check.sh
   ```
2. **Listen address before the package.** Stop if Tailscale has no
   address: an empty address would become `ListenStream=:9090`, which listens
   on every interface. The drop-in is persistent (in `/etc`), so a reboot
   cannot widen the listener.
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
3b. **Optional local-network access** (the Pi's LAN address must be private
   and reserved in the router's DHCP settings). Block the product account
   from Cockpit first, then add the LAN listener as `zz-lan.conf`, which
   must sort after `listen.conf`:
   ```sh
   ( set -e
     lan=<pi-private-lan-ipv4>
     grep -qxF plantmonitor /etc/cockpit/disallowed-users 2>/dev/null ||
         echo plantmonitor | sudo tee -a /etc/cockpit/disallowed-users
     sed "s/LAN_IPV4/$lan/" deploy/cockpit/cockpit-listen-lan.conf.example |
         sudo tee /etc/systemd/system/cockpit.socket.d/zz-lan.conf
     sudo systemctl daemon-reload
     systemctl show -P Listen cockpit.socket
     sudo systemctl restart cockpit.socket )
   ```
   `ss -ltn 'sport = :9090'` must then show exactly `127.0.0.1`, the
   Tailscale IP and the LAN IP.
4. **Tailscale admin console:** add a grant so only Michael's and Jesse's identities reach the Pi on `tcp:9090`.
5. **Viewer account and group:**
   ```sh
   sudo groupadd --system plantview
   sudo adduser <viewer>                  # no sudo, not in i2c, gpio or adm
   sudo usermod -aG plantview <viewer>
   ```
   The product's user is **not** used to log in to Cockpit.
6. **Page, root-owned and read-only**, from the PR checkout:
   ```sh
   sudo install -d -m 755 /usr/local/share/cockpit/plant-monitor
   sudo install -m 644 interface/cockpit/plant-monitor/* /usr/local/share/cockpit/plant-monitor/
   ```
7. **Exporter unit, runtime only and not enabled:**
   ```sh
   sudo install -m 644 deploy/cockpit/plant-monitor-view@.service /run/systemd/system/
   sudo systemctl daemon-reload
   ```
8. **Timing check: start the exporter, then measure right away** (read-only
   after the start; about 15 minutes, because the first dump waits for catch-up):
   ```sh
   sudo -v && sudo systemctl start plant-monitor-view@<product-user>.service &&
   python3 -I tools/pi_timing_check.py --unit plant-monitor-view@<product-user>.service \
       --product-unit plant-monitor@<product-user>.service --duration-s 900 |
       tee ~/pm-pr41-timing-$(date +%Y%m%d-%H%M%S).txt
   ```
   Run it as the product user, not as root: only its journal read uses
   `sudo -n journalctl`. It must end `RESULT: 0 failed, 0 not measured`
   (a check it could not make is not a pass). It measures:
   - start line to first heartbeat (under 60 s);
   - catch-up time on the soak logs under `CPUQuota=5%`;
   - each `storage-dump` run's duration;
   - the longest gap between snapshot `seq` changes, which must stay under
     the page's 15 s, including while a dump runs;
   - that `storage-dump` exited 0 on every file with no error;
   - that no snapshot in the window shows a `storage-dump` error (not only the last);
   - peak memory from `/proc` and the heartbeats against the 64 MiB budget, stating whether the budget is enforced (on the project Pi it is not), and no restart of any kind;
   - that the product unit's state did not change.

   Also check that `/run/plant-monitor-view/snapshot.json` is
   `-rw-r----- <product-user> plantview`.
9. **Browser check, from a tailnet device (and, with 3b, a LAN device):** log in to `https://<tailscale-ip>:9090` as the viewer:
   - the page loads, with no CSP or module errors in the browser console;
   - the product unit's state shows (D-Bus `GetAll` as a non-admin);
   - the "not running" banner shows, both readings are STALE, restarts show
     light=1, and `storage-dump` shows 21,127 records with `bad=0`;
   - stopping the exporter (`sudo systemctl stop plant-monitor-view@<product-user>.service`)
     removes its snapshot file (systemd deletes the runtime directory), so
     within one poll the header shows EXPORTER NOT RUNNING and a banner says
     the exporter is not running and nothing on the page is current. If the
     page still holds an earlier snapshot, its readings stay STALE or turn
     UNKNOWN; none shows CURRENT. Start it again afterwards;
   - just after the exporter starts, it replays the logs from the start over
     several ticks. Until it has read the whole supervisor log, the process
     rows show "catching up (log so far: …)", never a live state. With the
     product unit inactive, failed or waiting to restart after a crash, a
     log state such as running shows as "not running", and while the
     exporter is not current it shows as "unknown";
   - from a device on the Pi's local network, `https://<pi-lan-ip>:9090` shows the Cockpit login and the page works as the viewer;
   - logging in to Cockpit as the product account is refused (it is in `/etc/cockpit/disallowed-users`);
   - `ss -ltn` shows port 9090 on exactly `127.0.0.1`, the Tailscale IP and the Pi's LAN IP.
10. **Preservation check afterwards** (read-only). **First** compare the
    access times with step 0, before anything else reads the soak files
    (the checksum reads below could change them under `relatime`):
    `find /var/lib/plant-monitor ~/soak-20261204-173359* -printf '%A@ %p\n' | sort | diff ~/pm-atime-before-pr41.txt - && echo "atimes unchanged"`.
    Under `relatime` an unchanged atime is supporting evidence only, since
    not every read would have updated it. Then the product checkout, the
    product unit's state, the binary checksum, the file state baseline and
    the soak manifest (read with `noatime`), as before the deployment.

Record each check's result in the review record. A check that cannot be
done stays **pending** and blocks the merge.

**State on the project Pi (2026-12-08, as Jesse reported it):**
- the retest of `d374039` (sandbox, 900 s timing, preservation) passed, with the values above;
- the `a63255c` deployment (`pm-pr41-readings.sh`, page and exporter) passed with 0 failed checks: the exporter restarted, a 180 s snapshot check had a longest gap of 7.1 s, and preservation passed;
- the LAN listener is set up, and preservation passed after it;
- the page runs `5b56de5`; Jesse's browser checks over Tailscale are done, and preservation passed after them;
- the browser console is **not clean**. Both causes are in the installed Cockpit packages (337-1+deb13u2), which `dpkg --verify` shows unmodified:
  - **`unload` warnings:** from `unload` listeners in `base1/cockpit.js` (package `cockpit-bridge`) and `shell/shell.js` (`cockpit-system`);
  - **font 404:** `shell/shell.css` (`cockpit-system`) requests `shell/assets/fonts/RedHatText/RedHatTextVF.woff2`, but no installed package has a file there. `cockpit-ws` installs it as `static/fonts/RedHatText/RedHatTextVF.woff2`;
- Michael's LAN browser check is done, in his own words on PR #41 (2026-12-09 UTC). He logged in as `plantviewer` from his Mac over the Pi's local IP and saw:
  - the light and soil readings, the STALE labels and the stopped service status;
  - the recovery timeline, 21,127 stored records with 0 bad records, and recent logs.
  
  He did not verify the certificate fingerprint or check the browser console;
- the page's soil help text on the Pi (`5b56de5`) still says there is "no moisture percentage". That matched the Pi's hub at the time (`v0.1.0`; the Pi was updated to `467b63f` on 2026-12-09). #51 (merged) replaced this text, and the #51 page was installed on the Pi on 2026-12-09 ("Showing soil bands on the Pi");
- Tailscale connectivity works as intended, as Jesse reported it. That is not verification of the tailnet's owner or access policy, or proof that other devices are denied; both are still pending.

The exporter runs from the **runtime-only** unit in `/run/systemd/system`. It is not enabled, so after a reboot it is gone and the page shows UNKNOWN until the unit is reinstalled, or until the post-merge install. Memory is **measured but not cgroup-enforced**: the kernel boots with `cgroup_disable=memory`, so `MemoryMax=64M` has no effect there. `tools/pi_timing_check.py` reports the measured peak against the 64 MiB budget, and `LimitDATA=` is only a proposal.

**Roll back the PR deployment** (the product is untouched either way):
```sh
sudo systemctl stop plant-monitor-view@<product-user>.service
sudo rm /run/systemd/system/plant-monitor-view@.service && sudo systemctl daemon-reload
```
**Roll back LAN access only** (Tailscale and loopback stay):
```sh
sudo rm /etc/systemd/system/cockpit.socket.d/zz-lan.conf && sudo systemctl daemon-reload
sudo systemctl restart cockpit.socket && sudo systemctl stop cockpit.service   # ends open Cockpit sessions
sudo sed -i '/^<product-user>$/d' /etc/cockpit/disallowed-users              # optional: allow the product account in Cockpit again
```

## Install after merge

The steps are the same, from the **merged** commit, with two differences:
- the page is reinstalled from the merged checkout;
- step 7 installs the unit in `/etc/systemd/system/` and runs
  `sudo systemctl enable --now plant-monitor-view@<product-user>.service`.

During a later, separately authorized fresh run, also compare one hour with
the page open and one hour with it closed: light sample spacing, latency
and `hub_drops` in the soak report should not change.

## Showing soil bands on the Pi (done on 2026-12-09)

**Done:** Michael ran "Path for this Pi" below on 2026-12-09 at `cab73f6`; see `docs/reviews/M5-soil-band-pi-results.md`. The rest of this section is the plan as written before that run.

**Merging does not update the Pi.** Seeing soil bands in Cockpit needs the #51 page installed on the Pi, with a hub that writes `soil_moisture_band`.

**The Pi's state (2026-12-09).**
- **Checkout:** `~/plant-monitor` was fast-forwarded from `v0.1.0` to `main` at `467b63f` (#41, #49, #50) and rebuilt; `make` and `make test` passed.
- **Hub:** its hub already writes the band. A `LIVE` advice line showed `soil_moisture_band=MOIST`, `soil_median_counts=854`, `soil_moisture_estimate_pct=79`.
- **Product:** the installed `plant-monitor@.service` runs `~/plant-monitor/build/*`. It is **stopped and disabled at boot**, and starts only by hand.
- **Data:** `/var/lib/plant-monitor` holds every earlier run: the soak, the later `v0.1.0` run, and the `467b63f` readings. The `467b63f` hub recovered the storage log with 0 bad records and nothing removed, then appended to it. A copy taken before the update is in `~/pm-backup-20261209-143944`.
- **Page:** the installed page is the pre-#51 page (the same files as `~/plant-monitor-dashboard`, `5b56de5`), so it shows no band.
- **Exporter:** it runs from `~/plant-monitor-dashboard` with the runtime-only unit, and `storage-dump` from `~/plant-monitor/build`.

**What is left.** No C source, header or `Makefile` changed between `467b63f` and #52, so the hub and the evidence handling stay as they are. Only the page changes (#51: `parse.js`, `view.js`). This path needs:
- no second checkout;
- no drop-in;
- no `v0.2.0` tag;
- no move of the data folder.

### Path for this Pi (already on `main`)

On the Pi, logged in as the product account `plantmonitor` (so `$USER` names the right service instances), with sudo. No wiring changes, so power stays on. Stop at any step that does not print what it says.

1. **Confirm the starting state:**
   ```sh
   systemctl is-active plant-monitor@$USER.service      # inactive
   systemctl is-enabled plant-monitor@$USER.service     # disabled
   git -C ~/plant-monitor status --porcelain            # nothing
   git -C ~/plant-monitor rev-parse --short HEAD        # 467b63f (write it down for rollback)
   systemctl cat plant-monitor-view@$USER.service >/dev/null && echo loaded   # loaded
   ```
   - If the exporter unit is not loaded (it is runtime-only, so a reboot removes it), reinstall it by "Install after merge" (above) first. Note that that step installs the exporter in `/etc/systemd/system` and enables the **exporter** (not the product) at boot.
2. **Copy the data before anything writes again.** Nothing is moved or deleted. While the product is stopped, a plain copy is a consistent copy:
   ```sh
   sudo du -sh /var/lib/plant-monitor; df -h ~          # the copy needs that much free space
   STAMP=$(date +%Y%m%d-%H%M%S)
   sudo cp -a /var/lib/plant-monitor ~/pm-backup-$STAMP && sudo du -sh ~/pm-backup-$STAMP
   ```
3. **Fast-forward the checkout and test:**
   ```sh
   cd ~/plant-monitor && git fetch origin && git merge --ff-only origin/main
   git diff --stat 467b63f HEAD -- src include Makefile   # nothing: the product code is unchanged
   make && make test                                      # both exit 0
   sh tests/interface/lint_readonly.sh
   python3 -I -m unittest discover -s tests/interface -p 'test_*.py'   # OK
   ```
   - The Pi has no Node.js, so `make interface-test` stops at its Node step. The page's Node tests (`parse.test.mjs`) run on the desktop.
   - `make` rebuilds the same product code, so the hub keeps its behaviour and its storage format.
4. **Install the #51 page.** The exporter is unchanged:
   ```sh
   sudo install -m 644 ~/plant-monitor/interface/cockpit/plant-monitor/* /usr/local/share/cockpit/plant-monitor/
   for f in ~/plant-monitor/interface/cockpit/plant-monitor/*; do cmp -s "$f" /usr/local/share/cockpit/plant-monitor/$(basename "$f") || echo "DIFF $f"; done   # nothing
   ```
5. **Start the product by hand, never `enable`.** `hub.log` keeps earlier runs' lines, so count the recovery lines first:
   ```sh
   N=$(grep -c 'event=store_recovery' /var/lib/plant-monitor/run/hub.log)
   sudo systemctl start plant-monitor@$USER.service
   systemctl is-enabled plant-monitor@$USER.service     # still disabled
   systemctl is-active plant-monitor@$USER.service plant-monitor-view@$USER.service   # active, active
   sleep 10; test $(grep -c 'event=store_recovery' /var/lib/plant-monitor/run/hub.log) -gt "$N" && echo new-recovery   # new-recovery
   grep 'event=store_recovery' /var/lib/plant-monitor/run/hub.log | tail -1 | grep -o -E 'result=[A-Z]+|removed_bytes=[0-9]+'   # result=OK removed_bytes=0
   ```
6. **Verify the band.**
   - Soil is read every 60 s, the hub writes advice every 60 s, and it needs 3 valid soil readings in 10 minutes. Wait **4–5 minutes**, then run:
     ```sh
     grep 'event=advice' /var/lib/plant-monitor/run/hub.log | tail -1 |
         grep -o -E '^[A-Z]+|advice=[^ ]+|soil_median_counts=[^ ]+|soil_moisture_band=[^ ]+|soil_moisture_refs=[^ ]+'
     ```
   - **Expect:**
     - `LIVE`;
     - a median;
     - a band name;
     - `soil_moisture_refs=provisional`.
   - If the band is `none`, wait 2 more minutes and repeat.
   - **In Cockpit,** reload the page so the browser loads the new files. The soil row shows "hub soil band: <BAND> (hub median N raw counts; provisional reference band, not a calibration of this soil)" with `LIVE, CURRENT`.
   - **Watering advice:** a median from 353 to 500 gives `advice=WATER` (or `LOW_LIGHT_SOIL_DRY` once the light verdict is `LOW`, which takes priority); 352 or less gives `CHECK_SOIL_PROBE`.
   - **Record** the outputs and a screenshot in a new review record, and say plainly whether it worked.
7. **Stop by hand when the test is over:**
   ```sh
   sudo systemctl stop plant-monitor@$USER.service
   ```
   The next start reopens the same storage log.

**Rollback.** Only the page needs one: the product code is the same as `467b63f`. The pre-#51 page is still in `~/plant-monitor-dashboard`:
```sh
sudo install -m 644 ~/plant-monitor-dashboard/interface/cockpit/plant-monitor/* /usr/local/share/cockpit/plant-monitor/
```
- **The product:** leave it stopped and disabled (`sudo systemctl stop plant-monitor@$USER.service`).
- **The checkout:** it can stay on `main`. To rebuild exactly `467b63f`, run `git -C ~/plant-monitor checkout 467b63f && make -C ~/plant-monitor`. That leaves a detached HEAD; `git checkout main` returns.
- **The data:** never move it back over the folder, and never delete it. The copies from step 2 and `~/pm-backup-20261209-143944` are kept.
- **Not a rollback target:** no `v0.1.0` build is left on this Pi. Rebuilding `v0.1.0` would be a separate decision.

### Alternative for a Pi still on `v0.1.0` (separate checkout and drop-in)

This was the original plan. It is **not used on Michael's Pi**, which is already on `main`. It suits a Pi whose `~/plant-monitor` must stay at the evaluated `v0.1.0`, or a fresh installation that should start with an empty data folder. Where it says to start or roll back, it keeps the product **disabled at boot** too.

**What it changes.** The product runs main's hub (#44, #49, #51). That includes #49's `WATER` advice at a soil median from 353 to 500, which `v0.1.0` never gave.

**What it keeps:**
- `v0.1.0` (`~/plant-monitor`, never rebuilt);
- the unit file (a drop-in overrides only `ExecStart=`);
- the exporter unit and code (unchanged since `a63255c`, the version on the Pi);
- the 48-hour soak evidence (moved aside unchanged, with a checksum list, by the existing procedure).

**Decided for this plan:**

| Question | Decision | Why |
|---|---|---|
| Release | Tag `v0.2.0` on the commit that merges #52 (or later) | It must contain the drop-in, and it keeps `v0.1.0` as the evaluated release. |
| Where the build goes | A new clone at `~/plant-monitor-v0.2.0` | `~/plant-monitor` stays at `v0.1.0` for rollback and for the exporter's `storage-dump`. |
| Where new data goes | A fresh `/var/lib/plant-monitor`, after the old one is moved aside by `deploy/systemd/README.md`, "Keeping old evidence before a fresh run" | The new hub never touches soak evidence. The exporter's paths stay the same. |
| How the service runs it | The drop-in `deploy/systemd/plant-monitor-v0.2.0.conf` | Generated from the unit's `ExecStart=`. Only the 4 build paths differ. |
| `storage-dump` used by the exporter | Keep `v0.1.0`'s | Every storage and IPC source change since `v0.1.0` is comments only, so the record format is the same. |

**Checked on the desktop (WSL, systemd 259):**
- `systemd-analyze verify` exits 0 for `plant-monitor@<user>.service` with the drop-in.
- Negative control: without the drop-in's empty `ExecStart=`, verify refuses the unit ("more than one ExecStart="). This proves the drop-in is read.
- The Pi has systemd 257, so step 4 verifies again there.

**Steps (on such a Pi, with sudo).** No wiring changes, so power stays on. Stop at any step that does not print what it says.

0. **Check the exporter unit is loaded.** It was installed runtime-only for #41 (`/run/systemd/system`), so a reboot removes it:
   ```sh
   systemctl cat plant-monitor-view@$USER.service >/dev/null && echo loaded
   ```
   - If this prints nothing, install the exporter by "Install after merge" (above) before going on.
   - The exporter itself still runs from `~/plant-monitor-dashboard`; its code is unchanged.
1. **Tag the release on the commit that merges #52, or a later `main` commit.** Not #51's merge (`5b97664`), which lacks the drop-in. Then check the tag:
   ```sh
   git fetch origin && git tag -a v0.2.0 -m "v0.2.0: soil bands, WATER advice, Cockpit soil band" <#52-merge-commit>
   git cat-file -e v0.2.0:deploy/systemd/plant-monitor-v0.2.0.conf && echo has-drop-in   # has-drop-in
   git push origin v0.2.0
   ```
2. **Build beside `v0.1.0`:**
   ```sh
   git clone --branch v0.2.0 https://github.com/DarkEchoo/plant-monitor.git ~/plant-monitor-v0.2.0
   cd ~/plant-monitor-v0.2.0 && make && make test        # both must exit 0
   ls -l build/plant-supervisor build/plant-hub build/plant-capture
   git -C ~/plant-monitor describe --tags                # must still print v0.1.0
   ```
3. **Stop the exporter, then set the soak evidence aside.**
   - The exporter's sandbox bind-mounts `/var/lib/plant-monitor` when it starts, so it must not run across the move:
     ```sh
     sudo systemctl stop plant-monitor-view@$USER.service
     systemctl is-active plant-monitor-view@$USER.service   # inactive
     ```
   - **If access times matter as evidence,** record them before the checksum pass. `sha256sum` reads every file, which can update access times. The checksums verify contents only:
     ```sh
     mkdir -p ~/plant-monitor-evidence
     find /var/lib/plant-monitor -type f -printf '%A@ %p\n' > ~/plant-monitor-evidence/atime-before-move.txt
     ```
   - Then follow `deploy/systemd/README.md`, "Keeping old evidence before a fresh run", **steps 1–5**, exactly:
     - disable and stop the product (already stopped, so this only confirms it);
     - write the checksum list;
     - `mv` to `/var/lib/plant-monitor.before-$STAMP`;
     - check the list (no output, exit 0);
     - record `STAMP`, the moved folder and the manifest in `docs/hardware-acceptance.md`.
4. **Install the drop-in and check it:**
   ```sh
   sudo install -d -m 755 /etc/systemd/system/plant-monitor@.service.d
   sudo install -m 644 ~/plant-monitor-v0.2.0/deploy/systemd/plant-monitor-v0.2.0.conf \
       /etc/systemd/system/plant-monitor@.service.d/v0.2.0.conf
   sudo systemctl daemon-reload
   systemd-analyze verify plant-monitor@$USER.service    # no output, exit 0
   systemctl cat plant-monitor@$USER.service | grep -v '^#' | grep -c plant-monitor-v0.2.0/build   # 4
   ```
5. **Install the page** from the new clone (the exporter is unchanged):
   ```sh
   sudo install -m 644 ~/plant-monitor-v0.2.0/interface/cockpit/plant-monitor/* /usr/local/share/cockpit/plant-monitor/
   ```
6. **Start, product first, then the exporter:**
   ```sh
   sudo systemctl start plant-monitor@$USER.service        # by hand; not enabled at boot
   sleep 70; systemctl is-active plant-monitor@$USER.service      # active
   grep -c 'event=heartbeat_first' /var/lib/plant-monitor/run/supervisor.log   # 3
   pgrep -a plant- | grep -c plant-monitor-v0.2.0/build           # 4 (supervisor, hub, 2 captures)
   sudo systemctl start plant-monitor-view@$USER.service
   systemctl is-active plant-monitor-view@$USER.service           # active
   ```
7. **Verify the band.**
   - Soil is read every 60 s, the hub writes advice every 60 s, and it needs 3 valid soil readings in 10 minutes. A capture's first reading can be dropped as `connect_failed`. So wait **4–5 minutes**, then run:
     ```sh
     grep 'event=advice' /var/lib/plant-monitor/run/hub.log | tail -1 |
         grep -o -E '^[A-Z]+|soil_median_counts=[^ ]+|soil_moisture_band=[^ ]+|soil_moisture_refs=[^ ]+'
     ```
   - **Expect:**
     - `LIVE`;
     - a median;
     - a band name;
     - `soil_moisture_refs=provisional`.
   - If the band is `none`, wait 2 more minutes and repeat.
   - **In Cockpit**, the soil row shows "hub soil band: <BAND> (hub median N raw counts; provisional reference band, not a calibration of this soil)" with `LIVE, CURRENT`, and the same text in the hub-analysis notes.
   - **Record** the outputs and a screenshot in a new review record, and say plainly whether it worked.
8. **Rollback** (if any step from 4 on fails, or the result is not wanted). The aim is the state before step 3: drop-in removed, product **stopped and disabled**.
   ```sh
   sudo systemctl stop plant-monitor-view@$USER.service        # first: it holds the folder
   sudo systemctl stop plant-monitor@$USER.service
   sudo rm -f /etc/systemd/system/plant-monitor@.service.d/v0.2.0.conf
   sudo systemctl daemon-reload
   systemctl cat plant-monitor@$USER.service | grep -c plant-monitor-v0.2.0   # 0
   ```
   - **Only if `/var/lib/plant-monitor` exists** (i.e. step 6 ran): set the v0.2.0 run aside by the same evidence procedure, steps 2–5. If it does not exist, there is nothing to move.
   - **The soak evidence stays where step 3 moved it,** checked by its manifest. It is never moved back, and no hub is ever pointed at it.
   - **Restarting `v0.1.0` is a separate decision, not part of the rollback.** It would start a fresh `v0.1.0` run.
   - **Starting the exporter** again (`sudo systemctl start plant-monitor-view@$USER.service`) needs `/var/lib/plant-monitor` to exist. Without it the unit fails, because its `ReadOnlyPaths=` has no `-` prefix. So start it only after a product run has created the folder.
   - **The page:** the #51 page also works with `v0.1.0` ("not reported by this hub version"). The earlier page can be reinstalled from `~/plant-monitor-dashboard` if wanted.

**Not covered here:**
- A new soak or evaluation run.
- A light target.
- The intermittent `make asan` failures recorded in #51 (`make test` in step 2 is the gate).

## Uninstall

```sh
sudo systemctl disable --now plant-monitor-view@<product-user>.service
sudo rm /etc/systemd/system/plant-monitor-view@.service
sudo rm -r /usr/local/share/cockpit/plant-monitor
# Cockpit's listeners: stop the socket BEFORE removing the drop-ins.
# Without listen.conf's reset, cockpit.socket would fall back to its
# default and listen on port 9090 on every interface.
sudo systemctl disable --now cockpit.socket cockpit.service
sudo rm -f /etc/systemd/system/cockpit.socket.d/listen.conf /etc/systemd/system/cockpit.socket.d/zz-lan.conf
sudo systemctl daemon-reload
```

Then either remove the Cockpit packages, or keep them with `cockpit.socket`
disabled. Do not re-enable the socket without a listen drop-in. Optionally
also remove the viewer account and the `plantview` group, and the product
account's line in `/etc/cockpit/disallowed-users`. The product is untouched
either way.
