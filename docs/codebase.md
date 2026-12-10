# Codebase guide

How the code is organised, how the parts talk to each other, and where to
look before changing something. It connects the other documents; it does
not replace them. When this guide and a header or `docs/design.md`
disagree, the header and the design are the authority. Please fix this
guide.

- Requirements and team rules: `CLAUDE.md`
- Design, message formats and failure modes: `docs/design.md`
- Measured results and how to reproduce them: `EVALUATION.md`, `tools/eval/README.md`
- Installing and running on the Pi: `deploy/systemd/README.md`

## Programs and processes

The deployed system is three programs, run by one systemd unit
(`deploy/systemd/plant-monitor@.service`):

```text
systemd ── plant-supervisor ──fork/exec──► plant-hub          (:last, hb=hub)
                │                ├───────► plant-capture --sensor light (hb=light)
                │                └───────► plant-capture --sensor soil  (hb=soil)
                ◄── one heartbeat pipe per child (16-byte messages, every 10 s)

BH1750 0x23  ─I2C bus 1─► plant-capture (light) ─┐ wire v1, 48 bytes per reading,
Seesaw 0x36  ─I2C bus 1─► plant-capture (soil)  ─┴► Unix socket data/hub.sock
                                                     │
                                plant-hub: check ─► storage log (batched fdatasync)
                                           └─────► analysis ─► advice line in hub.log
```

Every process is single-threaded. The supervisor and the hub each run one
`pselect` loop with their stop signals blocked except inside `pselect`. The
capture process sleeps on absolute `CLOCK_MONOTONIC` deadlines.

| Program | Entry point | What it does |
|---|---|---|
| `plant-supervisor` | `src/supervisor_main.c` | Starts the children, watches exits and heartbeats, restarts with backoff, stops them in order |
| `plant-capture` | `src/capture_main.c` | One sensor: sample on a fixed period, send each result to the hub, log it |
| `plant-hub` | `src/hub_main.c` | The single writer of the storage log; runs the analysis and logs advice |
| `storage-dump` | `src/storage/storage_dump_main.c` | Decodes a storage log file (read-only) |
| `sensor-diag` | `src/sensors/sensor_diag_main.c` | One-shot hardware check of both sensors |
| `plant-soak-recorder` | `src/soak_recorder_main.c` | Observes the processes and logs during a soak (read-only) |
| `plant-soak-report` | `src/soak_report_main.c` | Summarises a soak from the recorder, text logs and storage |
| `plant-monitor` | `src/main.c` | `--simulate`: a SIMULATED demo of the analysis only |
| Cockpit exporter (optional) | `interface/exporter/plant_monitor_view.py` | Not part of the product. Reads the text logs, runs `storage-dump`, writes `/run/plant-monitor-view/snapshot.json`; runs as `plant-monitor-view@.service` |
| Cockpit page (optional) | `interface/cockpit/plant-monitor/` | Read-only page; reads only the exporter's snapshot and the product unit's status (D-Bus). See `deploy/cockpit/README.md` |

Which `.c` files each program links is listed in the `Makefile`, in its
`NAME_SRCS` variables.

### Files on the Pi

Paths are under `/var/lib/plant-monitor`. The unit's `StateDirectory=` creates
the folders; the programs create the files.

- `run/`:
  - `supervisor.log` and one `NAME.log` per child: `hub.log`, `light.log`, `soil.log`. Every child's stdout and stderr go to its log.
  - `supervisor.lock` (`flock`, single instance) and `supervisor.state` (clean or unclean stop of the previous run).
- `data/`:
  - the storage log `plant-0000000000000001.log` (`HUB_LOG_FILE_NAME`; simulated runs use a `SIMULATED-` prefix);
  - the hub socket `hub.sock` and `hub.lock`.

## Interfaces between the parts

| Interface | Format | Authority |
|---|---|---|
| Capture → hub | Wire v1: one 48-byte storage record v1 per reading, hub sequence 0, over a Unix-domain `SOCK_STREAM` socket | `include/ipc/wire.h`; design "Message contract (wire v1)" |
| Child → supervisor | Heartbeat v1: 16 bytes, little-endian, one `write` per message on an inherited pipe (descriptor 3) | `include/ipc/heartbeat.h`; design "Heartbeat messages" |
| Storage | Append-only file of 48-byte records with CRC-32. Batched; `fdatasync` per batch; recovery before reopening | `include/storage/record.h`, `log_writer.h`, `recovery.h`; design "Storage and data" |
| Text logs | One `key=value` line per event, starting `LIVE` or `SIMULATED` | `include/sensors/capture_log.h`, `include/hub/hub.h`, `include/supervisor/supervisor_linux.h` |
| Exporter → Cockpit page (optional) | One JSON snapshot, rewritten every 5 s | `interface/exporter/plant_monitor_view.py`, `interface/cockpit/plant-monitor/parse.js` |

Text-log lines are also an interface. The soak recorder and report
(`include/soak/kv.h`) and the scripts in `tools/eval/` parse them. Before
renaming or removing a key, search those for it.

**Units are in the names:** `_ns` (nanoseconds), `mono_ns` (`CLOCK_MONOTONIC`), `wall_ns` (`CLOCK_REALTIME`), `mlx` (millilux), `raw_counts`.

**Timestamps:** 0 means "missing" in records and on the wire, so a real reading of exactly 0 is stored as missing (`include/storage/capture_record.h`).

## Source layout and ownership

`CLAUDE.md` assigns ownership: "Jesse owns `src/sensors/` and I2C capture.
Michael owns `src/storage/` and `src/analysis/`. Shared and reviewed by both:
supervisor, interface, tests, and documentation", where ownership means
"first authorship and defense responsibility, not exclusivity". Rows below
that it does not name say so.

| Directory | Contents | Owner per `CLAUDE.md` |
|---|---|---|
| `src/sensors/`, `include/sensors/` | I2C transport (Linux backend and test mock), BH1750 and seesaw drivers, the capture core, its Linux seams, options and text log, `sensor-diag` | Jesse |
| `src/capture_*.c`, `include/capture_*.h` | `plant-capture`'s output sinks: hub socket, per-sensor store, heartbeat wrapper | Not named (part of the capture program) |
| `src/storage/`, `include/storage/` | Record format, CRC-32, log writer, recovery, `storage-dump` | Michael |
| `src/analysis/`, `include/analysis/` | Plant analysis and advice | Michael |
| `src/hub/`, `include/hub/` | Hub core and the `plant-hub` process, which hosts storage and analysis | Not named |
| `src/ipc/`, `include/ipc/` | Wire v1 and heartbeat v1 | Not named |
| `src/supervisor/`, `include/supervisor/` | Supervisor policy and process | Shared |
| `src/soak/`, `include/soak/` | Soak recorder and report | Not named |
| `tests/` | Tests | Shared |
| `docs/`, `README.md` | Documentation | Shared |
| `tools/`, `deploy/` | Evaluation tools, deployment | Not named |

Each module has a public header with its contract, and a `.c` file with its
implementation. Every file opens with a comment that says what it is: a
banner at the top, or for headers and program entry points a description
just after the include guard or includes. Headers are named
after the module (`include/storage/log_writer.h` for
`src/storage/log_writer.c`).

## Patterns used throughout

- **Pure core, thin Linux shell.** Policy and formats make no system calls, so they are tested with plain values: `supervisor.c`, `wire.c`, `heartbeat.c`, `plant_analysis.c` and the soak parsers. `hub.c` is close to this: it makes no socket, clock or signal calls, but writes through the log writer and a stdio stream. The process code around them (`supervisor_linux.c`, `hub_linux.c`, `capture_linux.c`) owns the descriptors, clocks and signals.
- **Syscall seams.** Files named `*_sys.h` (for example `src/storage/log_writer_sys.h`) declare a table of the system calls a module uses. The product passes the real table; tests pass one that fails, interrupts or shortens calls on request. A replacement must set `errno` exactly as the real call would.
- **Capture seams.** `capture_run` gets its devices, clocks, sleep, stop flag and output through `capture_env` and `capture_sink` (`include/sensors/capture.h`). The sinks are the socket, the store, and the heartbeat wrapper around either one.
- **Labels.** Every output line and record is LIVE or SIMULATED, as `CLAUDE.md` requires. A mock I2C device marks its readings SIMULATED, and the flag travels with the sample into the record (`STORAGE_FLAG_SIMULATED`) and every log line. Simulated and live records never share a storage file.
- **Errors.** Functions return a status and the failing stage, with `errno` where a system call failed; callers log them. Every name function (`*_name`) returns stable text for logs.
- **Resource ownership.** A struct that holds descriptors (the hub, the capture socket, the log writer, the I2C device) owns them until its close function. Descriptors are opened with `O_CLOEXEC` / `FD_CLOEXEC`. Children get `PR_SET_PDEATHSIG`, so they do not outlive the supervisor.

## Hardware

Both sensors are on I2C bus 1 (`/dev/i2c-1`, 3.3 V): the BH1750 at 0x23 and
the seesaw soil sensor at 0x36. Check the wiring rules in `CLAUDE.md` and
`docs/hardware-plan.md` before touching hardware.

- **Transport:** each transfer is one transaction ending in STOP. No repeated start, because both sensors need a STOP or a delay between the register write and the read (`include/sensors/i2c_transport.h`).
- **Linux backend:** binds the address with `ioctl(I2C_SLAVE)`, never `I2C_SLAVE_FORCE` (`include/sensors/i2c_linux.h`).
- **BH1750:** one-time H-resolution measurement, converted to millilux. Datasheet references are in `include/sensors/bh1750.h`.
- **Soil sensor:** software reset and hardware-ID check, then raw capacitance counts. There is no moisture percentage: calibration is the analysis's job (`include/sensors/seesaw_soil.h`).
- **Failure handling:** a failing sensor makes its capture report DEGRADED in its heartbeats and retry with backoff; the supervisor never restarts it for that reason (`docs/design.md`, "Architecture"; `include/ipc/heartbeat.h`).

## Tests

`make test` runs every test program. No test opens an existing `/dev/i2c-N`
(one checks the open error for a bus number that cannot exist), and no test
value is a measurement. Each test file starts with a comment describing its
fixtures. The kinds used:

| Fixture | Used by |
|---|---|
| Scripted I2C mock (`i2c_mock.h`): expected writes, reads and waits, never sleeps | `test_i2c_transport`, `test_bh1750`, `test_seesaw_soil`, `test_capture`, `test_sensor_diag`, `test_capture_store`, `test_capture_socket` |
| Fake clock and stop flag inside `capture_env` | `test_capture`, `test_capture_store`, `test_capture_socket`, `test_capture_hb_pipe` |
| Fault-injecting syscall tables (`*_sys.h`) | `test_storage_log`, `test_storage_recovery`, `test_hub`, `test_i2c_linux`, `test_capture_linux`, `test_capture_socket`, `test_soak_recorder`, `test_soak_linux` (real table), `test_supervisor_linux` (child guard) |
| Real files in a fresh `mkdtemp` folder, removed afterwards | storage, hub, capture-store, capture-socket, soak, `test_i2c_linux` and `test_supervisor_linux` tests |
| Real processes: `fork`, Unix sockets, pipes | `test_hub_linux` (hub in a child), `test_supervisor_linux` (with `test-fake-child` and `test-capture-sim`), `test_supervisor` (`fork` for exit statuses), `test_soak_linux` (real `/proc`), `test_soak_report_main` (runs the built program) |
| Stand-in programs | `tests/fake_child.c` (a scripted child for the supervisor); `tests/capture_sim_env.c` (the real `plant-capture` main with an always-failing fake device) |

Several tests count open descriptors before and after, to catch leaks. The
`*_linux` tests expect Linux.

`make asan` and `make memcheck` run the same tests under the sanitizers and
Valgrind. `CLAUDE.md` requires them for a change to count as done.

## Making a change

1. **Read first:** the module's header, the matching section of `docs/design.md`, and its tests. For a multi-file or algorithmic change, agree a plan with the partner first (`CLAUDE.md`).
2. **Style:** C17 with `-Wall -Wextra -Werror -pedantic`, no VLAs. Use cleanup labels in functions that hold several resources. Units go in names. Each function has a comment starting with its name; each file opens with a comment saying what it is.
3. **New module:** add `src/<dir>/<name>.c` and `include/<dir>/<name>.h`. In the `Makefile`, add its sources to every `NAME_SRCS` that links it, and add a test program to the `test` and `memcheck` targets (prerequisites and run lines).
4. **Checks:** run `make`, `make test`, `make asan` and, where Valgrind exists, `make memcheck`, and keep their output as evidence. Never weaken or delete a test to get a pass.
5. **Shared formats:** a change to wire v1, heartbeat v1, the record layout or a text-log key also needs the other side's agreement, a version or compatibility note, and a check of `tools/eval/` and the soak tools.
6. **Records:** commit on a feature branch as `M<n>: <what>`, open a PR for the partner's review, and add an entry to your `promptlogs/<Name>PromptLog/PROMPTLOG.md` for AI-assisted work.

## Decisions recorded

Decided by Michael on 2026-12-08, after this guide first listed them as open
questions:

1. **`--store-dir` mode: kept** as a legacy testing option. It runs one
   capture process without the hub (`capture_store.h`); `test_capture_store`
   covers it. The systemd unit and `tools/eval/` use `--hub-socket`.
   `docs/design.md` ("What we reuse") no longer plans to remove it. The
   program's usage text and `test_capture_args` still call the mode
   "TEMPORARY"; changing that string is a code change, left for later.
2. **"Proposed" wording in the design: removed** for the parts that are built
   and tested: the processes, sampling rates, heartbeats, the hub, wire v1,
   the storage record, batching and recovery, the 2 s drain, the 10 s and
   15 s stop timings, the latency definition, and the soak plan. Still marked as
   not built: file rotation, the 32 MiB cap and 30-day deletion, and the LAN
   interface. Some code comments and names still say "proposed" or
   "provisional" (`CAPTURE_PROPOSED_*` in `include/sensors/capture.h`, the
   supervisor timings in `include/supervisor/supervisor.h`); they were not
   changed here.

## Open questions found while documenting

These came up while writing this guide and the code comments. They were
recorded, not changed, because each one needs a team decision or a code
change. None of them alters behaviour.

1. **Cockpit dashboard.** Resolved: merged (PR #41, #51) and added to the
   program list and the interface table above.
2. **`tools/eval/cpu-window.sh`.** The open items raised in the PR #42
   discussion are still open. This change does not touch the script.
