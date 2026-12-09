# Plant Monitor

A Raspberry Pi device that measures the light and the soil moisture of one
plant, all day, and turns both into one piece of plant-care advice. It helps
answer two questions: is the plant getting enough light where it is, and does
its soil need water?

This is Jesse and Michael's CS-370 term project, at its final (TP3)
submission. The system is built, tested on the Raspberry Pi with both live
sensors, and evaluated (`EVALUATION.md`, code `v0.1.0`). The product works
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
  every valid record, cuts a torn end, and refuses damage a torn write cannot
  explain.
- **Analysis and advice.** The hub logs one `advice` line every 60 s: light
  exposure over the last 24 complete hours, a smoothed soil value, a soil
  trend (drying or rising), and one advice code. A provisional soil-moisture
  percentage is shown for reading only. It is not a calibration and gives no
  watering instruction (see "Limits" below).
- **Supervision.** `plant-supervisor` starts the hub and both captures, checks
  a heartbeat from each one every 10 s, and restarts a process that crashes
  or hangs. A systemd unit starts the supervisor at boot and restarts it if
  it fails.
- **Labels.** Every log line and record is `LIVE` or `SIMULATED`, and the two
  are never stored in the same file.

How the parts fit together: `docs/design.md`. The code, module by module:
`docs/codebase.md`.

## Hardware

1. Raspberry Pi 3 Model B+ with a soldered 40-pin header
2. Adafruit BH1750 light sensor
3. Adafruit STEMMA Soil Sensor (I2C capacitive)
4. Adafruit 4397 cable (JST-SH to female sockets): Pi header to BH1750
5. Adafruit 4424 cable (JST-SH to JST-PH): BH1750 to soil sensor
6. A good 5 V, 2.5 A Micro-USB power supply, and a microSD card

Both sensors use 3.3 V and share the Pi's I2C bus (SDA on physical pin 3,
SCL on pin 5). Follow the wiring steps in
[`docs/hardware-plan.md`](docs/hardware-plan.md). **Power the Pi off and
unplug it before connecting or disconnecting any cable**, and check the pin
labels, not just the wire colors.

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

   Every line should start with `LIVE` and show `valid=1`. A failed reading
   prints `valid=0 value=none` with the failing stage. Light is in millilux;
   soil is raw counts. `docs/hardware-acceptance.md` has the full hardware
   check.

## Build and test

```sh
make            # every program, in build/
make test       # every test program; stops at the first failure
make asan       # the tests with AddressSanitizer and UBSan, in build/asan
make memcheck   # the tests under Valgrind
make clean      # remove build/
```

- The tests use scripted, `SIMULATED` data. None of them needs the sensors.
- The `*_linux` tests need Linux. On macOS, `make test` stops at
  `test_i2c_linux`.
- `make asan` fails before `main` on the stock Raspberry Pi kernel, which has
  a 39-bit address space. Our Pi runs a custom 48-bit kernel for it
  (`docs/reviews/M3-pi-asan-va48.md`). On a stock Pi, run `make asan` on a
  Linux desktop instead.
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

With no light target or dry-soil threshold set, the advice is `COLLECTING`
for at least the first 20 hours, then `UNCALIBRATED`. The `uncalibrated=` field
names what is missing.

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

`sudo poweroff` or `sudo reboot` also stops the service in the same order.
Pulling the power while it runs can lose the readings not yet synced, up to
about 59 s. To keep the service from starting at boot:
`sudo systemctl disable --now plant-monitor@$USER.service`.

## Optional: Cockpit dashboard

A read-only web page in [Cockpit](https://cockpit-project.org/) that shows
the processes, the latest readings with their labels and ages, recovery
events and logs. It cannot change anything. A sandboxed exporter
(`plant-monitor-view@.service`) reads the monitor's logs and runs
`storage-dump`, and the page reads the exporter's snapshot.

- **Not part of the product.** The monitor runs the same with the dashboard
  absent, stopped or broken, and with networking disconnected. The product
  unit is unchanged.
- **Status:** it is in PR #41 (`cockpit-dashboard` branch) and is **not
  merged into `main` yet**, so its files are not in this branch. Its setup,
  tests (`make interface-test`) and Pi validation are in
  `deploy/cockpit/README.md` on that branch.
- **Access:** Cockpit listens on loopback, the team's Tailscale address and,
  optionally, the Pi's private LAN address. Tailscale is a team exception
  for this dashboard only. It is not instructor approval, and there is no
  public exposure.

## Results

From `EVALUATION.md` (Raspberry Pi 3 B+, live sensors, code `v0.1.0`):

- **Soak:** the installed service ran about 50 h without a reboot. In the
  official 48-hour window no process restarted, and every reading the hub
  accepted was stored: 0 rejected, 0 dropped, 0 bad records, 0 sequence
  breaks, no duplicates.
- **Faults:** after `kill -9` of a capture, the hub or the supervisor, the
  process was restarted and the hub recovered its log. Killing the hub loses
  its unsaved batch, as designed. A reboot stopped the
  service in order and it came back on its own. Turning Wi-Fi off for 5
  minutes changed nothing.
- **Load:** a second run, with all four cores busy for 30 minutes, lost no
  readings and had no gaps.

Each number in `EVALUATION.md` names its evidence file. `tools/eval/` has the
scripts that reproduce them.

## Limits

- **The advice is not calibrated.** No plant light target has been chosen,
  and dry soil was never measured, so the device gives no "needs water"
  instruction. The soil-moisture percentage uses provisional ends (300 and
  1,000 raw counts) that the team chose without measuring dry and wet soil.
- **Not built:** log-file rotation, the 32 MiB storage cap and 30-day
  deletion (the hub writes one file), and the LAN interface on `main`.
- **Not tested:** an unplugged sensor on the Pi, a real power loss, and
  running for weeks. `EVALUATION.md`, section 6, lists every limit.

## Repository map

- `src/`, `include/` - C17 systems core: sensors and capture, hub, storage,
  analysis, supervisor, soak tools; each header is its module's contract
- `tests/` - automated tests (`make test`)
- `deploy/systemd/` - the systemd unit, and how to install and test it
- `docs/design.md` - the final design, with a changelog since M2
- `docs/codebase.md` - code guide: programs, interfaces, tests, and how to
  make a change
- `docs/hardware-plan.md`, `docs/hardware-acceptance.md` - wiring, and the
  hardware checks
- `docs/problem-memo.md` - the user and the problem (M1)
- `docs/reviews/` - agent reviews and Pi results for each step
- `EVALUATION.md` - timing, CPU and memory, faults, and mechanism comparisons
- `tools/eval/` - read-only scripts that reproduce the evaluation's numbers
- `promptlogs/`, `reflections/`, `transcripts/` - each partner's prompt log,
  M5 reflection, and raw Claude Code `.jsonl` copies

Team rules, ownership and the hardware contract are in `CLAUDE.md`.
