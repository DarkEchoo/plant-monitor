# Plant Monitor

> **[How It Works website →](https://darkechoo.github.io/plant-monitor/)**
> Our public documentation site: interactive UML diagrams you can zoom and
> move around, the system architecture, and plain explanations of how the
> plant monitor works, from a sensor reading to stored data and advice.

A Raspberry Pi device that measures the light and the soil moisture of one
plant, all day, and turns both into one piece of plant-care advice. It helps
answer two questions: is the plant getting enough light where it is, and does
its soil need water?

This is Jesse and Michael's CS-370 term project, at its final (TP3)
submission. The system is built, tested on the Raspberry Pi with both live
sensors, and evaluated (`EVALUATION.md`). The evaluation ran tag `v0.1.0`;
`main` has changed since: the approximate soil-moisture estimate, `WATER`
advice from a 500-count dry-soil threshold, the optional Cockpit dashboard
with the hub's soil band, and documentation (see "Results"). The product works
fully offline: it makes no network calls, and no AI model or cloud service
runs in it.

## What it does

- **Two sensors, one I2C bus.** A BH1750 light sensor (0x23) and an Adafruit
  STEMMA soil sensor (0x36) on `/dev/i2c-1`. Light is read every 10 s in
  millilux, and soil every 60 s in raw capacitance counts. Every reading
  keeps both timestamps, its validity, and the I2C status and failure stage
  when it fails.
- **Separate processes.** One `plant-capture` process per sensor sends each
  reading to `plant-hub` over a Unix-domain socket (48-byte wire v1
  messages). A failing sensor is retried with backoff and reported as
  `DEGRADED`, and the other sensor keeps working.
- **Own storage layer.** The hub is the only writer of an append-only log of
  48-byte records with CRC-32. It batches records and calls `fdatasync` per
  batch (at most 32 records, or 59 s). At start it recovers the log: it keeps
  every valid record, keeps and counts damaged records in the middle, cuts a
  torn end, and refuses damage a torn write cannot explain.
- **Analysis and advice.** The hub logs one `advice` line every 60 s: light
  exposure over the last 24 complete hours, a smoothed soil value, a soil
  trend (drying or rising), and one advice code. When the smoothed soil
  value is 500 raw counts or less, the advice is to water the plant, unless
  it reads like air (the probe may be out of the soil). An approximate
  soil-moisture percentage is also shown for reading only (see "Limits"
  below).
- **Supervision.** `plant-supervisor` starts the hub and both captures. Each
  one sends it a heartbeat every 10 s. A process that crashes, sends no first
  heartbeat within 60 s, or goes 30 s without one, is restarted with
  backoff. A systemd unit starts the supervisor at boot and restarts it if
  it fails.
- **Labels.** Every log line and record is `LIVE` or `SIMULATED`, and the two
  are never stored in the same file.

How the parts fit together: `docs/design.md`. The code, module by module:
`docs/codebase.md`. Diagrams: the core modules
([`docs/diagrams/plant-monitor-core-uml-verified.svg`](docs/diagrams/plant-monitor-core-uml-verified.svg))
and the complete system
([`docs/diagrams/plant-monitor-complete-system.svg`](docs/diagrams/plant-monitor-complete-system.svg)).

## Hardware

1. Raspberry Pi 3 Model B+ with a soldered 40-pin header
2. Adafruit BH1750 light sensor
3. Adafruit STEMMA Soil Sensor (I2C capacitive)
4. Adafruit 4397 cable (JST-SH to female sockets): Pi header to BH1750
5. Adafruit 4424 cable (JST-SH to JST-PH): BH1750 to soil sensor
6. A good 5 V, 2.5 A Micro-USB power supply, and a microSD card

Both sensors use 3.3 V and share the Pi's I2C bus. On the Pi's header: 3.3 V
on physical pin 1 (never a 5 V pin), ground on pin 6, SDA on pin 3 and SCL
on pin 5. Follow the wiring steps in
[`docs/hardware-plan.md`](docs/hardware-plan.md). **Power the Pi off and
unplug it before connecting or disconnecting any cable.** Check the pin
labels, not just the wire colors, and check that each cable really fits;
do not trust its name. Keep the Pi and the connectors away from water.

## Set up a clean Raspberry Pi

We used 64-bit Raspberry Pi OS (Debian 13 "trixie", arm64). Run these on the
Pi as the user that will run the monitor.

1. **Enable I2C, install the tools, and reboot:**

   ```sh
   sudo raspi-config nonint do_i2c 0
   sudo apt update
   sudo apt install -y build-essential git i2c-tools valgrind
   sudo reboot
   ```

2. **Check your user is in the `i2c` group,** so the programs can open
   `/dev/i2c-1` without root. If `groups` does not list `i2c`, add it, then
   log out and back in:

   ```sh
   groups
   sudo usermod -aG i2c "$USER"
   ```

3. **Wire the sensors with the Pi powered off** (see "Hardware"). Power it on
   again and check that both sensors answer. Expect `23` and `36`, and
   nothing else:

   ```sh
   ls -l /dev/i2c-1
   /usr/sbin/i2cdetect -y 1
   ```

4. **Get and build the code.** The systemd unit expects the repository at
   `~/plant-monitor`:

   ```sh
   git clone https://github.com/DarkEchoo/plant-monitor.git ~/plant-monitor
   cd ~/plant-monitor
   make
   ```

5. **Read both sensors once,** before anything runs in the background:

   ```sh
   ./build/sensor-diag --bus 1
   ```

   Every line starts with `LIVE`. Each `event=measure` line should show
   `valid=1` (light in millilux, soil in raw counts); a failed reading shows
   `valid=0 value=none`. The last line should be `LIVE event=summary
   result=PASS failures=0 valid_readings=2/2` (one reading per sensor by
   default). `docs/hardware-acceptance.md` has the full hardware check.

## Build and test

```sh
make            # every program, in build/
make test       # every test program; stops at the first failure
make asan       # the tests with AddressSanitizer and UBSan, in build/asan
make memcheck   # the tests under Valgrind
make clean      # remove build/
```

- The tests use scripted, `SIMULATED` data. None of them needs the sensors.
- The build needs Linux: `make` and `make test` stop on macOS, because the
  I2C backend uses Linux-only headers. Single targets such as
  `make build/test_wire` still build there.
- `make asan` fails before `main` on the stock Raspberry Pi kernel, which has
  a 39-bit address space. Our Pi runs a custom 48-bit kernel for it
  (`docs/reviews/M3-pi-asan-va48.md`). On a stock Pi, run `make asan` on a
  Linux desktop instead.
- **Every Pi result in this project ran on that custom kernel**
  (`6.18.50-plantmonitor-va48`). The service has not been tested on a stock
  kernel, and the custom kernel's build steps are not recorded yet.
- `CLAUDE.md` counts a change as done only when `make`, `make test` and the
  sanitizer checks pass.

## Run it

### As a service (normal use)

Build first (see above). Then install and start the unit, as the user from
the setup. The instance name is that user:

```sh
sudo cp ~/plant-monitor/deploy/systemd/plant-monitor@.service /etc/systemd/system/
sudo systemd-analyze verify plant-monitor@$USER.service
sudo systemctl daemon-reload
sudo systemctl enable --now plant-monitor@$USER.service
systemctl status plant-monitor@$USER.service
```

`systemd-analyze verify` must print nothing for this unit. The service runs:

```
plant-supervisor --run-dir /var/lib/plant-monitor/run
  -- hub:last:hb=hub  plant-hub --data-dir /var/lib/plant-monitor/data
  -- light:hb=light   plant-capture --sensor light --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
  -- soil:hb=soil     plant-capture --sensor soil  --bus 1 --hub-socket /var/lib/plant-monitor/data/hub.sock
```

It needs no network: the unit allows only Unix-domain sockets
(`RestrictAddressFamilies=AF_UNIX`) and blocks all IP traffic
(`IPAddressDeny=any`). Run only one instance. `deploy/systemd/README.md`
explains every setting.

### Check it

The text logs are in `/var/lib/plant-monitor/run/` (`supervisor.log`,
`hub.log`, `light.log`, `soil.log`). Storage is in
`/var/lib/plant-monitor/data/`.

```sh
tail -n 20 /var/lib/plant-monitor/run/supervisor.log
grep 'event=advice' /var/lib/plant-monitor/run/hub.log | tail -n 1
~/plant-monitor/build/storage-dump /var/lib/plant-monitor/data/plant-0000000000000001.log | tail -n 1
```

`storage-dump` only reads the file. Its last line is the summary (`LIVE
summary records=… bad=0 sequence_breaks=0 … result=PASS`). For a complete
check, run it after stopping the service.

This version has a dry-soil threshold of 500 raw counts, and no light
target (there is no setting for one). When the smoothed soil value (the
median of up to 5 valid readings from the last 10 minutes, at least 3) is
500 or less, the advice is `WATER`. At
352 or less, the value is close to the probe's reading in air, so the
advice is `CHECK_SOIL_PROBE` instead of `WATER`. Otherwise the advice starts
as `NO_DATA`, is `COLLECTING` until the readings cover 80% of a full 24
hours (about 19 to 20 hours), and is then `UNCALIBRATED`. The
`uncalibrated=` field names what is not calibrated: `light_target`, and
`soil_dry_threshold`, because 500 is a team choice and not a measured
dry-soil point. The analysis starts empty whenever the hub starts, so a
restart or reboot starts `COLLECTING` again. If a sensor is not working, the
advice is `SOIL_ONLY` or `LIGHT_ONLY` instead, unless the soil alone calls
for `WATER` or `CHECK_SOIL_PROBE`.

### Simulated demo (no hardware)

```sh
./build/plant-monitor --simulate
```

This runs the analysis on built-in readings. Every line is labeled
`SIMULATED`. Graded runs and the live demonstration use the live sensors.

## Shut down safely

Stop the service before you power off, change the wiring, or run
`sensor-diag` (it resets the soil sensor):

```sh
sudo systemctl stop plant-monitor@$USER.service
tail -n 3 /var/lib/plant-monitor/run/supervisor.log
```

The supervisor stops both captures first, then the hub, which reads what is
left on its socket, writes and syncs its last batch, and exits. The log
should end with `event=supervisor_exit … status=0`. A requested stop is not
restarted.

Then shut the Pi down, and unplug it only after the green activity LED stops
blinking:

```sh
sudo poweroff
```

`sudo reboot` was tested to stop the service in the same order, and
`sudo poweroff` uses the same systemd stop. Pulling the power while it runs
can lose the readings not yet synced, up to about 59 s; a real power loss
has not been tested. To keep the service from starting at boot:
`sudo systemctl disable --now plant-monitor@$USER.service`.

## Optional: Cockpit dashboard

A read-only web page in [Cockpit](https://cockpit-project.org/), on the Pi,
for authenticated users. After logging in, it shows the live state of the
monitor: the processes, the latest light and soil readings with their
labels and ages, the latest advice code, recovery events and logs. It
cannot change anything. A sandboxed exporter (`plant-monitor-view@.service`)
reads the monitor's logs and runs `storage-dump` every 5 minutes, and the
page reads the exporter's snapshot, which is refreshed every 5 s.

The dashboard and the [How It Works website](https://darkechoo.github.io/plant-monitor/)
are different things. The dashboard shows the live readings of one Pi and
needs a login. The website is public documentation (`docs/index.html`,
served by GitHub Pages) and shows no live data.

- **Not part of the product.** The monitor runs the same with the dashboard
  absent, stopped or broken, and with networking disconnected. The product
  unit is unchanged.
- **Status:** built and merged (PR #41; the soil band, PR #51). Its setup,
  tests (`make interface-test`) and Pi validation are in
  `deploy/cockpit/README.md`. The soil band was checked on the Pi on
  2026-12-09 (`docs/reviews/M5-soil-band-pi-results.md`).
- **Access:** Cockpit's login page, on port 9090 over HTTPS, listens on
  loopback, the team's Tailscale address and, optionally, the Pi's private
  LAN address. Only the read-only viewer account can log in. Tailscale is a
  team exception for this dashboard only, recorded in `CLAUDE.md`; it is
  not instructor approval, and there is no public exposure. The page also
  reads the product unit's status over D-Bus.
- **Soil:** the page shows the hub's soil band (for example `MOIST`) beside
  the hub's median, labelled as a provisional reference band, not a
  calibration. It does not show the moisture percentage: that row reads
  "Calibration needed (no measured dry and wet soil references)". The
  advice code it shows (for example `WATER`) comes from the hub.

## Results

From `EVALUATION.md` (Raspberry Pi 3 B+, custom kernel, live sensors, tag
`v0.1.0`). The soil-moisture estimate and the `WATER` advice were added after
these runs, so they were unit-tested on the Pi but are not in them. The
Cockpit dashboard was also added later; its own Pi checks are in
`deploy/cockpit/README.md`. A short hardware check of `main` on the Pi
(2026-12-09, about 5½ minutes) is in `docs/reviews/M5-soil-band-pi-results.md`;
it is not part of the evaluation or the soak. To rerun exactly what was evaluated, use
`git checkout v0.1.0`.

- **Soak:** the installed service ran about 50 h without a reboot. In the
  official 48-hour window no process restarted, and every reading the hub
  accepted was stored: 0 rejected, 0 dropped, 0 bad records, 0 sequence
  breaks, no duplicates.
- **Faults:** after `kill -9` of a capture, the hub or the supervisor, the
  process was restarted and the hub recovered its log. Killing the hub loses
  its unsaved batch, as designed. A stopped (`kill -STOP`) capture or hub
  was found hung after about 25 to 27 s and restarted. A reboot stopped the
  service in order and it came back on its own. Turning Wi-Fi off for 5
  minutes changed nothing. Two Pi-test criteria were met only after both
  partners changed them on 2026-12-04: after `kill -9` of the supervisor,
  systemd killed the hub instead of letting it exit cleanly, and a stopped
  hub lost 6 readings with only 1 logged as dropped (`EVALUATION.md`,
  section 4).
- **Load:** a second run, with all four cores busy for 30 minutes, lost no
  readings and had no gaps, but the slowest wake-ups grew from 0.25 ms to
  about 2.5 ms. The Pi hit its soft temperature limit for most of the run,
  and its real CPU clock was not measured. This run used a hand-started
  supervisor, not the service, and the end of its window was rebuilt from
  the logs.

Each number in `EVALUATION.md` names its evidence file. `tools/eval/` has the
scripts that compute sections 1, 2, 3 and 5. They need the raw logs, which
are not in git (`tools/eval/README.md`).

## Limits

- **The advice is only partly calibrated.** No plant light target has been
  chosen, so light is reported but not judged. The watering threshold (500
  raw counts) and the soil-moisture percentage's ends (300 and 1,000) were
  chosen by the team from our sensor's readings in air (about 322) and in
  freshly watered soil (about 850). Published readings of the same sensor
  support only the reading in air and the sensor's upper limit, not the
  threshold or the band edges
  (`docs/reviews/M5-soil-band-external-evidence.md`). Completely dry soil
  was never measured, so both are approximate.
  The `WATER` advice has not been run on the Pi with real dry soil. There
  is no hysteresis: while the soil dries slowly through about 480 to 520
  counts, the advice can switch between `WATER` and the other codes from
  one minute to the next.
- **Not built:** storage-file rotation, the 32 MiB storage cap and 30-day
  deletion. The hub writes one storage file, which grows by about 0.46 MiB a
  day with no limit, and the text logs also grow. A larger log makes the hub
  start more slowly (8.8 s at 1,000,000 records; the first heartbeat must
  come within 60 s).
- **Not tested:** an unplugged sensor on the Pi, a real power loss, and
  running for weeks. `EVALUATION.md`, section 6, lists every limit.

## Repository map

- `src/`, `include/` - C17 systems core: sensors and capture, hub, storage,
  analysis, supervisor, soak tools; each header is its module's contract
- `tests/` - automated tests (`make test`)
- `deploy/systemd/` - the systemd unit, and how to install and test it
- `deploy/cockpit/`, `interface/` - the optional read-only Cockpit dashboard
  and its sandboxed exporter
- `docs/index.html`, `docs/diagrams/` - the How It Works website (GitHub
  Pages) and its UML diagrams
- `docs/design.md` - the final design, with a changelog since M2
- `docs/codebase.md` - code guide: programs, interfaces, tests, and how to
  make a change
- `docs/hardware-plan.md`, `docs/hardware-acceptance.md` - wiring, and the
  hardware checks
- `docs/problem-memo.md` - the user and the problem (M1)
- `docs/reviews/` - agent reviews and Pi results for each step
- `EVALUATION.md` - timing, CPU and memory, faults, and mechanism comparisons
- `docs/evaluation/` - figures for `EVALUATION.md`
- `tools/eval/` - read-only analysis scripts for the evaluation's numbers, and
  the load test's step scripts (`tools/eval/loadtest/`, which start processes)
- `promptlogs/`, `reflections/`, `transcripts/` - each partner's prompt log,
  M5 reflection, and raw Claude Code `.jsonl` copies

Team rules, ownership and the hardware contract are in `CLAUDE.md`.
