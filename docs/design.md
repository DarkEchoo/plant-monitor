# Design document (M5, final)

This is the final design of the plant monitor as built, tested and
evaluated at M5. It started as the M2 outline. Measured results are in
`EVALUATION.md`, and `docs/codebase.md` maps the design to the code. A few
parts are still planned and are marked as not built: file rotation, the
32 MiB cap and 30-day deletion (see "Storage and data"), and the optional
LAN interface. The two TODOs below (how the LAN interface reads from the
hub, and numerical evaluation targets) are still open.

## Changes since M2

The last M2 version is from 2026-10-26 (PR #5). Since then:

* **M4, hub and IPC (2026-11-30 to 12-02):** added "Hub and IPC": one hub
  as the single writer over a Unix-domain socket, the wire v1 message
  contract, processing stages, loss classes, where readings wait, the
  planned shutdown, and text-log rules. Added the heartbeat message format,
  the sample-to-storage latency definition, and the measured 4,096-byte
  `SO_SNDBUF` request.
* **M4, storage and soak tools (2026-12-02 to 12-03):** extended
  "Recovery" with what counts as damage, the cases recovery refuses, and
  syncing even when nothing is removed. Added the plan for the 48-hour
  test, with the soak recorder and report.
* **M4, analysis (2026-12-03):** added "Analysis as built": soil
  smoothing, state and trend, 24-hour light exposure, sensor status, and
  the advice table.
* **M4, supervisor (2026-12-03 to 12-04):** hub heartbeats to
  `plant-supervisor`, the slow-disk risk, and the systemd unit running
  every child with heartbeats.
* **M5 (2026-12-08):** dropped the "proposed" and "to be confirmed"
  wording for the parts that are built and tested, and corrected
  statements that were out of date. Kept `--store-dir` as a legacy testing
  option instead of removing it. Replaced the M2 outline heading with
  this opening.
* **M5, watering threshold (2026-12-09):** the dry-soil threshold is set
  by default to 500 raw counts, so a soil median at or below it gives
  `WATER` advice, after the `CHECK_SOIL_PROBE` check. The `NEEDS_WATER`
  band now ends at the threshold (400–500), and `GETTING_DRY` is 501–749.
  See "Analysis as built".

## Architecture

Processes:

* Soil-capture process: collects soil-moisture readings through I2C
* Light-capture process: collects light readings in lux through I2C
* Analysis/storage hub: stores raw readings, and calculates daily light exposure and moisture changes from them
* Supervisor: checks process heartbeats and restarts a process if it stops responding
* Optional LAN-only interface: displays the plant’s current conditions and recent history (built as the optional read-only Cockpit dashboard, PR #41 and #51; see `deploy/cockpit/README.md`)

The main goal is to determine whether the plant’s current location provides enough light. Soil moisture will provide additional context so the device can distinguish between low-light conditions and possible watering problems.

Sampling rates (the defaults in `include/sensors/capture.h`, used in the 48-hour soak):

* BH1750: one reading every 10 seconds
* Soil sensor: one reading every 60 seconds

Main data flow:

```text
BH1750 (0x23) --I2C via /dev/i2c-1, 1 reading / 10 s--> light-capture
light-capture --Unix-domain socket, 1 message / 10 s (reading + both timestamps + driver status)--> hub

Soil sensor (0x36) --I2C via /dev/i2c-1, 1 reading / 60 s--> soil-capture
soil-capture --Unix-domain socket, 1 message / 60 s (reading + both timestamps + driver status)--> hub

hub --analysis on each new reading--> current plant-care recommendation
hub --batched append, about 7 readings / min--> log file on microSD (fdatasync per batch)

supervisor --starts and restarts (fork/exec, waitpid)--> light-capture, soil-capture, hub
light-capture, soil-capture, hub --pipe per child, 1 heartbeat / 10 s--> supervisor
```

Storage and analysis both run inside the hub process. Each process is single-threaded: each capture process runs one read-and-send loop that wakes every 10 seconds (the light process reads its sensor on every wake, and the soil process reads its sensor on every sixth wake), and the hub waits on its sockets in one event loop. See "Hub and IPC" below.

Heartbeats (contract v1, `include/ipc/heartbeat.h`):

* Each child sends one heartbeat every 10 seconds, starting right after it starts up, which is well within the 60-second startup requirement.
* The supervisor creates one pipe per child before starting it. It watches all the heartbeat pipes and child exits using `pselect` and `waitpid`.
* A process is treated as hung after 30 seconds without a heartbeat.
* A sensor error does not cause a restart. The capture process keeps sending heartbeats marked `DEGRADED` and retries the sensor itself.
* Heartbeats keep running during retry backoff. The backoff is a timed wait inside the same 10-second wake loop, never one long blocking sleep, so a failing sensor never makes the process look hung, however long the sensor stays down. Retry rules, used by `capture_run`: retry waits are capped at 8 sampling intervals. `bh1750_init` or `soil_init` runs again after it fails, after a failed I2C transfer during a measurement, or after 3 rejected readings in a row.
* A process that crashes or goes silent is restarted.

### Heartbeat messages

Format (contract v1, implemented in `include/ipc/heartbeat.h` and `src/ipc/heartbeat.c`). Each heartbeat is one fixed 16-byte binary message, written in little-endian order with one `write()`. Because 16 bytes is far below `PIPE_BUF`, a write from the one child on that pipe is atomic.

| Bytes | Field | Contents |
| ----- | ----- | -------- |
| 0-3 | Magic | The ASCII bytes `PMHB` |
| 4 | Version | Heartbeat-format version, currently 1. Any change to the layout or meanings gets a new version |
| 5 | Process | 1 = light capture, 2 = soil capture, 3 = hub |
| 6 | State | 0 = `OK`, 1 = `DEGRADED` |
| 7 | Reserved | 0 |
| 8-15 | Monotonic time | The child's `CLOCK_MONOTONIC` in nanoseconds when it sent the heartbeat, or 0 if the clock read failed (0 means missing, as in wire v1) |

* **Supervisor checks:** it reads each pipe into a 16-byte buffer per child and checks a message only once all 16 bytes have arrived. A message is valid if the magic, version, process (matching the child started on that pipe), state, and reserved byte are all correct. Only a valid heartbeat resets the 30-second hang timer. The supervisor uses its own receive time for hang detection, never the time in the message.
* **Malformed heartbeat:** logged with the reason and counted. It does not reset the hang timer, so a child that sends only malformed heartbeats is treated as hung after 30 seconds.
* **Partial heartbeat:** a partial message at end-of-file is discarded, logged, and counted. End-of-file on the pipe is otherwise handled as the child exiting, using `waitpid`.
* **Child side:** the pipe's write end is non-blocking. If the write fails with `EAGAIN`, the child logs it and skips that heartbeat. If it fails with `EPIPE` (the supervisor is gone), the child logs the error and exits with a nonzero status. Every heartbeat is also written to the child's text log.

**Optional interface (decided):** the Cockpit dashboard never reads from the hub. Its sandboxed exporter (`interface/exporter/plant_monitor_view.py`) reads the text logs, runs `storage-dump` on the storage log, and writes a snapshot in `/run/plant-monitor-view`; the page reads only that snapshot, and the product unit's status over D-Bus (`deploy/cockpit/README.md`).

## Hub and IPC

Built and tested: the hub (`src/hub/`), wire v1 (`src/ipc/wire.c`) and the capture socket sink (`src/capture_socket.c`). The deployed systemd unit and the 48-hour soak use this path.

The goal is one working path from both sensors, through one hub, into one shared log. Some readings may be lost during a failure. The system does not try to prevent every loss. It counts readings at each processing stage below, reports the gaps it can detect, marks the rest as possible or unknown losses (see "Loss classes"), and never invents readings. It cannot always show exactly which readings are missing or how many.

### Processing stages

Each reading passes through these stages. Counts and logs use these names.

| Stage | Meaning |
| ----- | ------- |
| Sampled | A capture attempt finished and got a source sequence number, whether the sensor read succeeded or not |
| Socket-accepted | `send()` returned 48. The kernel queued the bytes, and nothing more is known |
| Dropped | Never socket-accepted. Capture logs the source sequence number and the reason |
| Received | The hub has read all 48 bytes of the message |
| Accepted / rejected | The message passed or failed the checks in "Message contract (wire v1)" |
| Appended | The record is in the log writer's memory buffer |
| Written, not synchronized | `write()` returned, but no successful `fdatasync` covers the record yet. This includes records whose sync failed (`storage_log_flush` keeps them counted as buffered after a failed sync) |
| Stored | A successful `fdatasync` covers the record |

Only stored records are claimed to survive a crash or power loss.

### What we reuse

* **Capture:** `capture_run` stays the same. A new `capture_sink` sends each reading to the hub and keeps writing the existing text log.
* **Messages:** `storage_record_from_sample` and the 48-byte storage record below. The storage format does not change.
* **Storage:** `log_writer`, the START record code, and `storage-dump`.
* **Linux code:** the existing clock, clock-trust, and stop-signal code. The hub also blocks stop signals except while it waits (see "Shutdown").

The older `--store-dir` mode (one log per sensor, no hub) is kept as a legacy testing option (decided 2026-12-08): it runs one capture process without the hub, and `test_capture_store` covers it. The systemd unit and `tools/eval/` do not use it; the deployed path is `--hub-socket`. `plant-capture` takes exactly one of `--store-dir` or `--hub-socket`.

### Socket and messages

* The hub listens on a Unix-domain socket, and each capture process connects to it. All sockets are non-blocking, so neither side can get stuck waiting for the other.
* We use `SOCK_STREAM`. It does not keep messages separate, but every message is exactly 48 bytes, so the hub collects 48 bytes per connection before decoding one. `SOCK_SEQPACKET` would keep messages separate, but macOS does not support it for Unix-domain sockets, so we could not run those tests on a Mac.
* Each message is one encoded light or soil record with its sequence number set to 0. The capture process fills in everything else, including both timestamps and the source sequence number. Failed sensor readings are sent too, as invalid records. The exact rules are in "Message contract (wire v1)".
* The socket carries only readings. Supervisor heartbeats use the pipes described in "Heartbeat messages".
* Capture requests `SO_SNDBUF` = 4,096 bytes (`CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES`) before it connects, so that while the hub is stalled capture starts logging `socket_full` drops after fewer readings instead of hiding a long backlog in the kernel. When it connects, it logs the requested value and the actual value from `getsockopt`; if the request fails, that is logged and the kernel default is used. Socket capacity is reported only as a measurement with its platform, message size, and test conditions. On the Pi (Raspberry Pi 3 B+, aarch64, Linux 6.18.50-plantmonitor-va48, December 2), a non-blocking `AF_UNIX` stream socket whose peer never reads, sending 48-byte messages, measured 3 runs each: a 4,096-byte request gave an actual 8,192 bytes and accepted 11 sends before `EAGAIN`; the default 212,992-byte buffer accepted 278 sends; a 1-byte request gave 4,608 bytes and 6 sends. Jesse's Ubuntu desktop (x86-64, Linux 7.0) gave the same counts. At the light rate (one reading every 10 s), 11 messages are about 110 s of a stalled hub. This describes only the socket queue. It is not a limit on lost readings, because readings can also be lost in hub memory or before they are stored (see "Where readings wait").

### Message contract (wire v1)

One shared module encodes and checks messages for both the capture sink and the hub. Michael first-authors it and Jesse reviews it and writes the sender-side tests.

**Version policy.** Wire v1 is storage record v1 with sequence number 0, plus the rules below. Any change to the layout, to a flag's meaning, or to these rules gets a new version number. The hub logs and rejects every version other than 1.

A message is accepted only if all of these hold:

* **Header:** the magic value, version 1, and CRC are correct.
* **Type:** light or soil. START records from senders are rejected.
* **Sequence numbers:** the hub sequence number is 0. The source sequence number is at least 1, and increases within a connection.
* **Flags:** only bits 0-3 are used. `SIMULATED` matches the hub's mode. `CLOCK_UNTRUSTED` may be either value.
* **Stages:** a valid record has failure stage, I2C status, and errno all 0. An invalid record has a nonzero failure stage from its own sensor's stage list (`bh1750_stage` 1-7 for light, `soil_stage` 1-11 for soil) and an I2C status that is a defined `i2c_status` value (0-4).
* **Sensor values:** a valid soil reading is at most 4095 counts (`SOIL_CAPACITANCE_MAX_VALID_COUNTS`). A valid light reading is at most the driver's maximum, `bh1750_raw_to_mlx(65535)`, which is 54,612,500 millilux. An invalid light reading has value 0. An invalid soil reading carries the rejected value only for `SOIL_STAGE_HW_ID` or `SOIL_STAGE_RANGE`, and 0 for every other stage.
* **Timestamps:** 0 is reserved to mean "missing" in wire v1, for both clocks. `TIME_UNAVAILABLE` set means at least one timestamp is 0. `TIME_UNAVAILABLE` clear with either timestamp 0 is rejected. Because one flag covers both clocks, a reader tells which clock is missing by which timestamp is 0. Documented limitation: a real clock reading of exactly 0 would be reported as missing, never invented. `stored_time` in `capture_record.c` treats `ns <= 0` as missing, for sensor readings and START records alike. Separate "wall clock unavailable" and "monotonic clock unavailable" flags in reserved bits 4-5 were considered and left for a possible v2.

**Malformed messages.** The hub logs the reason, counts it, never stores it, and closes only that connection, because a byte stream cannot be realigned after a bad message. A partial message at end-of-file is discarded and counted.

### Capture behavior

* The capture process connects when it has a reading to send and no open connection, then keeps that connection open.
* If the connection has closed and none of the reading was sent, capture reconnects and tries that reading once more.
* If the reading still cannot be sent, or the socket is full, capture drops it, logs its source sequence number and the error, and keeps running. It tries to connect again at the next reading if needed. There is no queue of unsent readings.
* If only part of a reading was sent, capture closes the connection and counts the reading as dropped. The hub discards the incomplete message. A partly or fully sent reading is never sent again, so reconnecting cannot create duplicates.
* There are no acknowledgements. A successful send only means the reading was socket-accepted. It does not prove that the hub received or stored it.
* Source sequence numbers start at 1 each time a capture process starts, and keep counting when it reconnects. A dropped reading still uses its number, so the loss can leave a gap.

### Hub behavior

* **One writer:** only the hub writes the shared log. It checks each message, gives it the next sequence number (`writer.next_sequence`), and appends it. Sequence numbers show the order in which the hub accepted readings, while the timestamps show when they were taken.
* **Message checks:** the hub accepts only messages that follow "Message contract (wire v1)".
* **Connections:** the hub allows up to 8 open connections. It accepts, logs, and immediately closes any extra ones. If `accept` fails because no file descriptors are available, the hub logs the error and stops watching for new connections until the next heartbeat. The first valid message sets a connection's sensor. Later messages must be from the same sensor, and their source sequence numbers must increase. Only one open connection can send for each sensor. The hub logs each new sensor connection and its first source sequence number. It reads existing connections, including any final data before a disconnect, before accepting new ones.
* **Bad messages:** the hub logs the problem and closes only that connection. The other sensor keeps working.
* **Data folder:** one existing, private folder holds the log, the socket, and a lock file. The hub takes a non-blocking `flock` before it removes an old socket or opens the log, so a second hub cannot use the same folder. If the lock is already taken, the new hub logs an error and exits. The lock stays open with close-on-exec, and the kernel releases it if the hub crashes. The lock file is never deleted. The hub removes the old path only if it is a socket. Both the hub and capture refuse a socket path that does not fit in `sun_path`, including its ending zero byte.
* **Live and simulated data:** each uses its own folder. After taking the lock, the hub refuses to start if the folder has logs of the other type. It checks this before recovery, or anything else, changes the log files or socket.
* **Startup:** the hub runs recovery (see "Recovery"), then writes and flushes a START record before it accepts readings. A folder can be reused: an existing log is recovered and its numbering continues.
* **Timing:** the event loop wakes for socket activity, a 10-second heartbeat, and log flushes, even when no readings arrive. The first heartbeat is logged at startup. When the oldest unsaved record (`oldest_buffered_ns`) is 59 seconds old, the hub calls `storage_log_flush`, to leave some room before the 60-second deadline. It does not use `storage_log_flush_if_due` for this, because that call does nothing before 60 seconds. A slow disk write can still go past the deadline.
* **Shutdown:** see "Planned shutdown" below. The hub blocks SIGTERM and SIGINT before it first checks the stop flag. It waits with `pselect`, which unblocks them only during the wait, so a stop signal cannot be missed just before it waits. `pselect` also works on macOS. Every descriptor it watches must be below `FD_SETSIZE`.
* **Storage failure:** after a write or sync failure, the hub logs the error and the range of sequence numbers that may not be saved: `next_sequence - buffered_records` through `next_sequence - 1`. This includes the newest record if its append filled the batch and the flush failed. The hub closes the log, then exits with a nonzero status. It does not retry on the same open log. Recovery must run before that log is used again. Any other append error is logged as a rejected record.
* **Stuck hub:** if the hub is stuck but its socket is still open, sends can keep working until the socket is full, and unread messages are lost when the hub is stopped. Under `plant-supervisor` (`:hb=hub`), a stuck hub is found by its missed heartbeats (see "Hub heartbeats and a slow disk").

Every system-call error is checked and logged. All output and logs are labeled `LIVE` or `SIMULATED`.

### Hub heartbeats and a slow disk

With `--heartbeat-fd N` (plant-supervisor adds `--heartbeat-fd 3` for a `NAME:hb=hub` child), the hub sends one contract v1 message (process 3, state `OK`) right after each `heartbeat` line in its text log: the first once START is synced, then every 10 seconds. It uses the shared encoder in `src/ipc/heartbeat.c`. A descriptor that is not open, not writable, or not a pipe is a configuration error: the hub logs `heartbeat_fd_invalid` and exits 2 before it takes the lock or touches the data folder. A full pipe (`EAGAIN`) skips that heartbeat and logs `heartbeat_pipe_full`. `EPIPE`, any other write error, or a short write logs `heartbeat_pipe_failed` and stops the hub with status 1, like any other fatal error.

**Known risk: a slow disk can get a healthy hub killed and lose readings without a log line.** The hub is single-threaded. `storage_log_flush` (`write` and then `fdatasync`) runs inside the event loop: from the 59-second flush timer, when a batch fills, and at shutdown. While that call is blocked, no heartbeat is sent. The supervisor treats the hub as hung 30 seconds after its last valid heartbeat. Heartbeats are 10 seconds apart, so a stall of about 20 to 30 seconds is enough, depending on when it starts. The supervisor then sends SIGTERM and, 10 seconds later (the hub is a `:last` child), SIGKILL. The hub keeps SIGTERM blocked outside `pselect`. If the stall ends within those 10 seconds, the pending SIGTERM starts a planned shutdown at the next pass of the event loop. That shutdown must still finish (drain, final write and `fdatasync`, on the same slow disk) before the SIGKILL, which a late heartbeat does not cancel. Otherwise the SIGKILL ends the hub. If the blocked call is in an uninterruptible disk wait, the kill completes only when that wait ends.

What a kill at that point can lose:

* **The writer batch:** up to 32 records, or up to about 59 seconds of readings. If the stall was in `write`, records not yet written are lost. If it was in `fdatasync`, the written records are in the page cache: they survive the kill (recovery keeps them), but not a power loss.
* **Socket queues and partial-message buffers:** everything the hub had not read yet is lost (see "Where readings wait").
* **No hub log line names the lost range.** Under SIGKILL the hub cannot log its unsaved sequence range as it does after a storage error. The evidence is the supervisor's `child_hung` and `child_kill` lines, the next run's `store_recovery` line and START record (always a possible gap), and the report's source-sequence and time-gap checks across that START. After a restart, the hub's own `possible_gap` check starts fresh, so it does not cover this case. Readings still in flight are unknown losses (see "Loss classes").

The same applies at startup: the first heartbeat goes out only after recovery and the START sync, so these must finish within the supervisor's 60-second first-heartbeat deadline.

We accept this risk instead of keeping heartbeats going from a second thread. A heartbeat that keeps beating while storage is stuck would hide a genuinely stuck hub, and detecting that is the point. We have not measured how long `fdatasync` can stall on the Pi's microSD card. The `store_sync` lines from the 48-hour soak are where to check whether stalls come anywhere near 20 seconds. The systemd unit starts the hub as `hub:last:hb=hub`, with no `:once`, so this risk applies during the soak: a hub killed this way is restarted and recovers its log, and the `child_hung name=hub` lines in `supervisor.log` show each time it happened.

### Where readings wait

After a reading is socket-accepted, it can wait in four places before it is stored. None of them survives every failure:

| Place | Size | Hub hangs | Hub crashes or is killed | Power loss |
| ----- | ---- | --------- | ------------------------ | ---------- |
| Kernel socket queue | Up to `SO_SNDBUF` and the receiver's buffer; measured, not assumed (see "Socket and messages") | Fills up, then capture drops new readings with `EAGAIN` | Lost | Lost |
| Hub partial-message buffer | Under 48 bytes per connection | Kept in memory | Lost | Lost |
| Writer batch (appended) | Up to 32 records, or about 60 seconds | Kept in memory, not stored | Lost | Lost |
| Written, not synchronized | Normally empty; holds a batch after a failed sync | Not stored | May or may not reach the disk | May or may not reach the disk |

Readings lost from these places are **unknown** losses unless a later check finds them (see "Loss classes"). The socket measurement limits only the first row, so it is not a limit on lost readings.

### Planned shutdown

1. The supervisor stops both capture processes first and waits for them to exit (the hub is a `:last` child).
2. The hub gets SIGTERM. It closes its listening socket, so it accepts no new connections.
3. **Drain:** the hub reads each open connection until end-of-file or `EAGAIN`, for at most 2 seconds in total (`HUB_DRAIN_LIMIT_NS`). Each complete message is checked and appended as usual. A partial message at end-of-file is discarded and counted.
4. If the 2-second limit is reached, the hub stops reading. For each connection still open, it logs the sensor and the last received source sequence number, and logs that any later readings on that connection are **unknown**, not zero.
5. The hub flushes and synchronizes the log, and logs the stored sequence range.
6. It closes the log, removes the socket, releases the lock, and exits with status 0.

If the final write or sync fails, the hub logs the error and the range that may not be saved (as in "Storage failure"), still removes the socket and releases the lock, and exits with a nonzero status.

The supervisor waits 10 seconds (`SUPERVISOR_STOP_LAST_NS`) after SIGTERM before it sends SIGKILL to the hub. A SIGKILL loses everything in the kernel socket queue, the partial-message buffers, and the writer batch, and leaves anything written but not synchronized uncertain. The hub cannot log at that point, so the supervisor logs the SIGKILL, and the report treats everything after the hub's last logged stored range as unknown.

### Text logs and stopping

* **Where logs go:** during the 48-hour test, each program writes its text log directly to a file, not through an SSH terminal or pipe. The test is started so that an SSH disconnect does not stop any process.
* **Failed log writes:** capture and the hub both ignore SIGPIPE. If either one cannot write its text log, it reports the error on stderr if possible, cleans up, and exits with a nonzero status. The hub still tries to flush and close the storage log first. `plant-capture` already stops on a failed log write. A failed socket send is different: capture logs the dropped reading and keeps running.
* **Times:** every event and status line from capture, the hub, the supervisor, and the test recorder has a `CLOCK_MONOTONIC` time in nanoseconds. If the clock read fails, the line has the error instead. Capture's heartbeat and exit lines carry `mono_ns`, or `mono_ns=none` and `mono_errno` when the clock read failed, so a failed read is never printed as a made-up value (`include/sensors/capture_log.h`). Each program logs the boot ID when it starts, or the error if it cannot be read. After each successful sync, the hub logs the range of sequence numbers that were saved.
* **Stopping capture:** because `capture_run` stays the same, a stop can take up to one tick (10 seconds at the current rate), plus any work in progress. At that rate, a planned stop waits 15 seconds (`SUPERVISOR_STOP_FIRST_NS`) before using SIGKILL. If work takes longer, capture can still be killed before it finishes cleanly.

### Finding missing readings

### Loss classes

Losses are reported in three separate classes, and their counts are never added together:

* **Detected gaps:** a skipped source sequence number within one capture run (one capture process from start to exit).
* **Possible gaps:** a capture restart, a hub restart, a START record, or a reconnect the logs cannot explain. The size may be zero or more.
* **Unknown losses:** readings that may exist but cannot be checked: at the end of a run, still in flight in one of the places in "Where readings wait", or not yet synchronized. Unknown losses are never reported as zero.

The final report gives the sampled, socket-accepted, dropped, received, accepted, rejected, and stored counts separately for each sensor, plus the three loss classes. Losing readings while the hub is down is accepted, as long as it is counted and documented.

The hub's sequence numbers alone cannot show that a reading was lost. A reading can be lost before it gets one, and after a crash, recovery can reuse the numbers of unsaved records. We check each sensor separately, using two other fields that are already in every reading:

1. **Source sequence number.** If it skips ahead within one capture run (for example, from 5 to 8), readings 6 and 7 are a detected gap. If it repeats or goes down on a new connection, the capture process restarted. If the new run's first saved number is above 1, its earlier readings are missing. Numbers alone cannot always separate a restart from a gap, so the hub logs a jump between connections as a possible gap. After a hub restart, the first number it receives from each sensor only sets a starting point.
2. **Time between readings.** The final report uses the monotonic timestamps to find gaps longer than 1.5 times the expected interval (15 seconds for light and 90 seconds for soil at the current rates). This also finds readings that were never taken because of retry backoff, delays, or downtime. The report estimates how many readings are missing from the length of the gap.

**Capture restarts:** every known capture restart is a possible gap of unknown size, even if the new run starts at 1 and the time gap is short. If the report cannot tell whether a new connection was a reconnect or a restart, it also marks a possible gap, even when the source sequence numbers are consecutive. The report uses the hub's connection log and the capture logs, because the stored records do not show connections.

The two checks can find the same gap, so their counts are not added together. A skipped source number suggests a reading was attempted but not saved. A time gap with no skipped numbers usually means no reading was taken, but after a restart the cause may be unknown.

An invalid reading that was saved is a failed sensor reading, not a missing one. A START record always marks a possible gap. Monotonic times from different boots are never compared. If a timestamp is missing, or the report cannot tell whether two readings are from the same boot, the size of the gap is reported as unknown.

**Limits:** the saved records cannot always show the exact cause or number of missing readings. Even one capture restart can hide a lost reading. For example, reading 100 is saved, reading 101 is lost, and the new run saves reading 1 only 11 seconds after reading 100. The restart is marked as a possible gap, but that does not prove a reading was lost. Capture logs and supervisor restart logs can help explain these cases, but the most recent lines can also be lost in a power failure. The report does not claim zero loss when the evidence is incomplete: such cases are possible gaps or unknown losses.

### Build and test order

Each step is a small change with tests first, a fresh-context review, and a partner review:

1. Message encoding and checks for every rule in "Message contract (wire v1)", including split, combined, incomplete, and invalid messages, and the `stored_time` change for 0 timestamps.
2. The hub: two senders, shared numbering, flushes when no readings arrive, one bad sender, final data before a disconnect, storage errors, a failed text log write, the connection limit, a stop signal just before the wait, a second hub, mixed live and simulated logs, and cleanup.
3. The capture sink and `--hub-socket`: no hub, reconnecting, a full socket, partial sends, a failed text log write, and a path that is too long. These tests use a fake listener. Restarting the real hub on the same path is tested after recovery is built.
4. A live test on the Raspberry Pi with both sensors and one log. Restart one capture process while the other keeps running, and check the log with `storage-dump`.
5. Storage recovery, then the supervisor. Recovery must work before the supervisor restarts the hub on an existing log. File rotation and retention, analysis, and the 48-hour test tools are separate changes. The test tools must be ready before the practice run.

Portable code can be tested quickly on a Mac, but a step is done only after `make`, `make test`, `make asan`, and `make memcheck` pass on the Raspberry Pi. Before a commit, the code is copied over SSH to a new folder under the Pi's home folder for these checks. The Pi's `/tmp` is stored in memory, so it is not used for storage tests. Automated tests use simulated data and never open a real I2C device.

**Ownership (agreed):** Michael writes the hub and first-authors the shared message module. Jesse reviews it and writes the sender-side tests. Jesse writes the capture sink and first-authors the C supervisor, and Michael reviews it. Both review all of it.

## Mechanism mapping

* **D — Custom storage layer:** The system will use an append-only log with batched writes and an `fsync` policy. We will test whether the log can recover after a write is interrupted.
  * *Why:* The analysis needs days of history, not single readings: daily light exposure, repeated low-light days, and soil-moisture trends. The Raspberry Pi has no battery, so power can be lost in the middle of a write. With an append-only log, a power loss during a write can only damage the end of the file, so recovery can drop an incomplete final record and keep every earlier one that was synced. Batching writes limits wear on the microSD card, and writing the layer ourselves lets us choose and defend when data is flushed with `fsync`.
* **E — Multi-process architecture:** The sensor processes will send readings to a central hub through Unix-domain sockets. A supervisor will detect and restart a process if it crashes.
  * *Why:* The two sensors fail independently, and the failure-mode table requires a failed sensor to be marked unavailable while the healthy one keeps reporting. Running each sensor in its own process means a crash in one capture process cannot stop the other or corrupt the hub's log. Both sensors still share one I2C bus, so a bus fault can stop both. The supervisor turns a crash into a recorded exit status and a restart with backoff, giving the evidence the failure-mode table lists instead of a silent stop.

## Failure-mode table

| Component       | Failure                               | Detection                              | Response                                                         | Required evidence                               |
| --------------- | ------------------------------------- | -------------------------------------- | ---------------------------------------------------------------- | ----------------------------------------------- |
| Soil capture    | Sensor disconnected, I2C read fails, or reading rejected | Failed transaction or driver rejection (`HW_ID`, `RANGE`) | Mark moisture as unavailable and retry with backoff | Error count, failure stage, and DEGRADED-state log |
| Light capture   | Sensor disconnected or I2C read fails | Failed driver step                     | Mark light as unavailable and stop making light recommendations  | Error count, failure stage, and DEGRADED-state log |
| Capture process | Process is killed or crashes          | Child exit status or missed heartbeat  | Restart the failed process without stopping the healthy process  | Exit status, backoff, and restart log           |
| Hub             | Hub is stopped, or its socket is full | Failed connect or send in capture      | Drop and log the unsent reading, keep capturing, and try again at the next reading | Dropped source sequence numbers and errors |
| Hub             | Process crashes or gets stuck | Exit status, or no heartbeat for 30 s (plant-supervisor, `:hb=hub`) | Supervisor restarts the hub, which runs recovery and writes a START record; the report marks a possible gap | Exit status or signal, restart log, and START record |
| Hub             | A slow `write` or `fdatasync` blocks the event loop for 20-30 s or more | Supervisor finds no hub heartbeat for 30 s | SIGTERM, then SIGKILL 10 s later; restart (the unit runs the hub without `:once`) runs recovery and writes START. Up to 59 s of buffered readings may be lost (see "Hub heartbeats and a slow disk") | `child_hung` and `child_kill` lines, `store_recovery`, START record, report gap checks |
| Hub             | Invalid message or second sender for a sensor | Hub message and connection checks | Close only that connection and keep the other sensor working | Rejection reason and count |
| Storage         | Write is interrupted or incomplete    | Return value and recovery scan         | Ignore the incomplete final record and preserve valid records    | Recovery count and affected byte offset         |
| Storage         | Write or `fdatasync` fails while the hub is running | Log writer error | Log the sequence range that may not be saved, then exit with an error | Error, stage, sequence range, and exit status |
| I2C bus         | Both sensors stop responding          | Errors from both capture processes     | Report a shared bus failure and retry without inventing readings | Errors from both sensors and degraded-state log |

## Storage and data

Built and tested (`include/storage/`, the hub, and the 48-hour soak): the record format, clock trust, batching and fsync, and recovery. **Not built yet:** file rotation, the 32 MiB cap and 30-day deletion in "Files and retention"; the hub writes one file, `plant-0000000000000001.log`.

### Record format

The hub stores one fixed 48-byte binary record for each sensor reading. Light and soil readings are stored as separate records because they are sampled at different rates (every 10 seconds and every 60 seconds), so a combined row would have to pair readings that were not taken together. Each record is written field by field in little-endian order so the layout does not depend on compiler padding.

| Bytes | Field | Contents |
| ----- | ----- | -------- |
| 0-3 | Magic | The ASCII bytes `PLNT` (`0x50 0x4C 0x4E 0x54`) in this file order; read as a little-endian u32 this is `0x544E4C50` |
| 4 | Version | Record-format version, currently 1 |
| 5 | Record type | 1 = light, 2 = soil, 3 = START (written each time the hub starts) |
| 6-7 | Flags | Bit 0 `VALID`, bit 1 `SIMULATED`, bit 2 `CLOCK_UNTRUSTED`, bit 3 `TIME_UNAVAILABLE`; other bits are 0 |
| 8-15 | Sequence number | Assigned by the hub, increases by one for every record |
| 16-23 | Wall-clock timestamp | `CLOCK_REALTIME` in nanoseconds, read by the capture process when the measurement attempt completes |
| 24-31 | Monotonic timestamp | `CLOCK_MONOTONIC` in nanoseconds, read by the capture process right after the wall clock |
| 32-35 | Sensor value | Valid light: `illuminance_mlx` (millilux, lux × 1000) from `bh1750_raw_to_mlx`. Valid soil: raw `capacitance_counts`. Invalid soil: the driver's `rejected_value`. Otherwise 0 |
| 36 | I2C status | `i2c_status` (u8) from the failing step's `i2c_result` |
| 37 | Failure stage | Driver stage (u8): `bh1750_stage` for light, `soil_stage` for soil |
| 38-39 | errno | `os_errno` (u16) from the failing step's `i2c_result` |
| 40-43 | Source sequence number | Counter from the capture process, starting at 1 each time it starts; used with the timestamps to find missing readings (see "Finding missing readings") |
| 44-47 | CRC-32 | CRC-32/IEEE of bytes 0-43, stored little-endian |

**Valid reading.** `VALID` is set only when the driver reports overall success (`stage == BH1750_STAGE_NONE` or `SOIL_STAGE_NONE`). I2C status alone is not enough: a soil `SOIL_STAGE_HW_ID` or `SOIL_STAGE_RANGE` rejection has `io.status == I2C_STATUS_OK`, and its record is still invalid.

**Failure detail.** An invalid record keeps the driver's failure stage and, when there is one, the rejected value, so it can say why it is invalid. A valid record has bytes 36-39 all 0, and a START record has bytes 32-39 all 0. Three rules follow from the driver result types:

* The two stage enums reuse the same numbers for different steps (for example, 2 is `BH1750_STAGE_POWER_ON` for light and `SOIL_STAGE_RESET` for soil), so byte 37 is decoded using the record type in byte 5.
* `os_errno` is an `int`. Linux errno values are small positive numbers, so they fit in u16. A value outside 0-65535 is stored as `0xFFFF`.
* Only the soil driver has a rejected value: the ID read for `SOIL_STAGE_HW_ID` and the counts for `SOIL_STAGE_RANGE`. `bh1750_status` has none, so an invalid light record stores 0 in bytes 32-35.

The record does not store `requested_len` or `transferred_len` from `i2c_result`. For a short transfer, those go in the text log.

**Timestamps.** For sensor readings, both timestamps are taken in the capture process, never by the hub. The hub takes the timestamps only for its own START record. Right after each measurement attempt completes, successful or not, the capture process reads `CLOCK_REALTIME` and then `CLOCK_MONOTONIC`. The timestamps therefore mark when the sensor read completed, not when it started, which matches `sensor-diag`. Both values travel to the hub in the socket message with the reading and driver status. If either `clock_gettime` call fails, that timestamp is stored as 0, `TIME_UNAVAILABLE` is set, and the `errno` is logged. No time is ever invented.

**Clock trust.** At the same moment, the capture process checks whether the wall clock is trusted and sets `CLOCK_UNTRUSTED` if it is not (see "Clock trust" under "Files and retention").

**CRC.** The checksum is CRC-32/IEEE with the reflected polynomial `0xEDB88320`, initial value `0xFFFFFFFF`, and final XOR `0xFFFFFFFF`. Its check value for the ASCII string `123456789` is `0xCBF43926`.

Only raw readings are stored. Daily light exposure, recent soil-moisture change, and the plant-care recommendation are recalculated from these records, so they cannot disagree with the data they came from. Records always use the sequence number for ordering, not the wall clock, because the Raspberry Pi 3B+ has no real-time clock and its time can be wrong after a power loss with networking disconnected. See "Clock trust" below for when the wall clock is used at all.

### Files and retention

**Clock trust.** The wall clock is trusted only while Linux reports that it has synchronized during the current boot. The check is `adjtimex()` called with `modes = 0`: the clock is trusted when the call returns a value other than `TIME_ERROR` and `STA_UNSYNC` is clear. The kernel starts every boot with `STA_UNSYNC` set, and only a time-synchronization daemon clears it. With networking disconnected, the clock therefore stays untrusted, which is the normal case for this device. The state is checked fresh every time it is needed, never remembered: the kernel can set `STA_UNSYNC` again if synchronization stops. If `adjtimex()` fails, the clock is treated as untrusted and the `errno` is logged.

**File names and rotation.** Each log file is named after the sequence number of its first record: `plant-<16 hex digits>.log`, or `SIMULATED-plant-<16 hex digits>.log` for simulated runs. The hub starts a new file when the next record would make the current file larger than 1 MiB (1,048,576 bytes). That limit is 21,845 records, about two days of readings. When the clock is trusted, the hub also starts a new file at each UTC date change. While the clock is untrusted, the date is never used.

**32 MiB cap.** Total log storage is limited to 32 MiB (33,554,432 bytes), counting every log file in the data folder, whether the clock is trusted or not. At startup and before opening each new file, the hub deletes the oldest files by first sequence number until the existing files plus one full 1 MiB file fit within 32 MiB. It never deletes the file being written.

**30-day deletion.** When the clock is trusted, files older than 30 days are also deleted when the hub starts and at each UTC date change. A file's age comes from the wall-clock timestamp of its last record, and only if that record has `CLOCK_UNTRUSTED` and `TIME_UNAVAILABLE` clear. A file without such a record is never deleted by date, only by the size cap. While the clock is untrusted, nothing is deleted by date.

**Logging.** Every deletion is logged with the file name, its sequence-number range, and the reason (size cap or age).

At about 10,000 records per day, this is roughly 0.46 MiB per day and 14 MiB for 30 days, so the 32 MiB cap keeps about 67 to 69 days of history.

### Batching and fsync

The hub buffers records in memory and writes them at least every 60 seconds, or sooner when the buffer reaches 32 records. After each batch it calls `fdatasync`, so synced data survives a crash or power loss. It also flushes before a clean shutdown and before switching to a new file, and it syncs the log directory after creating or deleting a file.

The device requires continuous external power and has no built-in battery. A sudden power loss can still lose up to about 60 seconds of readings in the writer batch, plus anything in the other places listed in "Where readings wait". The analysis treats that time as unknown instead of pretending readings existed.

### Recovery

After the folder check in "Live and simulated data" passes, the hub:

1. Scans the most recent log file, which is the one containing the highest valid sequence number. It never uses the wall clock to choose, because the Raspberry Pi's clock can be wrong after a power loss. It reads the file one 48-byte record at a time and checks the `PLNT` magic value, version, CRC, and sequence order. Until rotation exists there is only one file, `plant-0000000000000001.log` (or its `SIMULATED-` form).
2. Keeps every valid record.
3. Removes an incomplete or damaged end of the file with `ftruncate`, then syncs the file. A damaged record in the middle of the file is skipped and counted instead of deleting the valid records after it.
4. Continues the sequence number from the last valid record.
5. Records what recovery did in the logs: bytes removed, the byte offset of the damage, skipped records, and the last valid sequence number.
6. Writes a START record so the analysis treats the time before it as a gap.

**What counts as damage.** A record is damaged only if its magic value, version, or CRC fails. That is what an interrupted write leaves. A damaged record followed by a valid one is in the middle; damaged records after the last valid one, plus any partial record, are the damaged end.

**Refused, not repaired** (agreed by both partners). Recovery changes nothing, logs the reason, and the hub exits nonzero when:

* A record passes its CRC but cannot be ours: an unknown type or reserved flag, the other mode's `SIMULATED` flag, or a sequence number other than the file's first sequence plus the record's position. The writer gives every record the next number, so a torn write cannot cause these.
* A non-empty file has no valid record. START is synced first, so we cannot show the file is ours.
* The damaged end is longer than one batch plus a partial record (32 × 48 + 47 = 1,583 bytes). The writer syncs every batch and stops for good after a failed sync, so a crash or power loss can tear at most the last batch. Longer damage points to media corruption, and those bytes are evidence.

**Sync even when nothing is removed.** After a crash (not a power loss), records the hub wrote but never synced can still be read from the page cache, so recovery keeps them. It then syncs the file before the new START, so every record before START is durable. This holds after a crash or a kill, not after an earlier failed `fdatasync`: Linux may already have dropped or cleaned those pages, so a later sync can succeed without saving them. After a storage failure, the unsaved range the hub logged (see "Storage failure") stays unknown even if recovery keeps records in it.

**Reused numbers.** Readings that were in the writer batch when the hub was killed were never written, so their sequence numbers are given again after the new START (see "Finding missing readings"). A skipped middle record keeps its place in the file, so `storage-dump` still counts it as bad; the soak report compares that count with the hub's `store_recovery` line.

## Analysis plan

The BH1750 will measure the amount of light reaching the plant throughout the day. The system will combine these readings over time instead of making a decision from one reading. This will allow it to estimate daily light exposure and identify repeated low-light days.

The soil sensor will track whether the soil is wet, stable, or drying. This information will help the system produce recommendations such as:

* The plant is receiving enough light and its moisture level is normal.
* The plant is not receiving enough light, but its soil moisture is normal.
* The plant is receiving enough light, but its soil is drying quickly.
* The plant has low light and wet soil, so adding more water may not help.
* A sensor is unavailable, so the system cannot make a complete recommendation.

The system will be calibrated for one specific plant and location. Because the BH1750 measures illuminance in lux rather than plant-usable photosynthetic radiation, the project will describe its result as an estimate of light exposure rather than an exact biological measurement.

### Analysis as built (`src/analysis/plant_analysis.c`, agreed December 3)

The analysis runs inside the hub. Every accepted reading is passed to it, and the hub logs one `advice` line with the first heartbeat, then every 60 seconds, and once more when it stops (`trigger=close`). The analysis makes no clock, file or heap calls, so every rule is tested with hand-made input. It uses only the monotonic times of one boot and integer arithmetic.

* **References:** the references are measured values (`docs/reviews/M4-sensor-calibration-results.md`): soil in air about 322 raw counts, and moist soil about 850. **850 is the moist reference, not a sign of overwatering.** There is no measured dry point, and no plant or daily light target has been chosen. The dry-soil threshold, which is also used for decisions, is a team decision (2026-12-09, below), not a measurement. The light target starts unset. Each `advice` line names what is not calibrated: `uncalibrated=light_target,soil_dry_threshold`, because the threshold stays listed until `soil_dry_threshold_measured` is set from a dry-soil measurement.
* **Soil smoothing:** the median of the last 5 valid soil readings no older than 10 minutes, and only with at least 3 of them. Single soil readings spread by about ±30 counts (SD) in moist soil.
* **Soil state:** `NEAR_AIR` at or below 322 + 30 (probe out of the soil, or very dry soil), `AT_MOIST_REF` at or above 850 − 55, and `BELOW_MOIST_REF` between them. 55 is about three times the error of a 5-reading median. `DRY` at or below the dry threshold, which is **500 raw counts** by default (decided by the team on 2026-12-09 from the air and freshly watered references, not from a measured dry-soil point; a later check of published measurements of this sensor found none that supports 500 or any other dry-soil level, see `docs/reviews/M5-soil-band-external-evidence.md`). `NEAR_AIR` is checked first, so a median of 352 or less gives `CHECK_SOIL_PROBE`, never `WATER`: the probe may be out of the soil. The threshold must lie between the `NEAR_AIR` bound and the moist band (`plant_analysis_init` refuses it otherwise). There is no hysteresis: a 5-reading median varies by about 18 counts, so soil drying slowly through about 480–520 can switch the advice between `WATER` and the other codes from one minute to the next. A configuration may still leave the threshold unset; then `DRY` never occurs and soil below the moist reference gets no watering advice.
* **Moisture estimate (provisional, added 2026-12-08):** the same median is also shown as an estimated percentage on a straight line from 300 raw counts (0%) to 1000 (100%), rounded and clamped to 0–100: `(median − 300) × 100 / 700`. It has a descriptive band: under 400 `VERY_DRY`, 400–500 `NEEDS_WATER`, 501–749 `GETTING_DRY`, 750–849 `HEALTHY_DAMP`, 850–949 `MOIST` (moist or recently watered) and 950 and up `VERY_WET` (check the soil). `GETTING_DRY` starts just above the default dry threshold (2026-12-09), so with the default settings a `NEEDS_WATER` median is also `DRY`. **These ends and bands were chosen by the team without a dry-soil measurement. They are not a calibration**, and every `advice` line says so (`soil_moisture_refs=provisional`). Published measurements of this sensor support only a probe-in-air reading (about 320–360) and a high end near the sensor's limit (an arithmetic bound of 1023 in current firmware source; about 1015 measured on older or unknown firmware), not the interior band edges (`docs/reviews/M5-soil-band-external-evidence.md`). The dashboard shows the band beside the raw median and never chooses one itself. The estimate is reported only. It sets no soil state and no advice code: the soil state alone decides `DRY` and `WATER`, and a high reading alone is never called overwatering. The probe in air reads about 322, so it shows about 3%: 0% is a chosen end, not "no water". Once dry and wet soil are measured, their medians replace 300 and 1000 and the line says `measured`. The bands are fixed raw counts and do not move with those ends, so they must be reviewed at the same time. If the threshold is changed, the threshold alone decides `DRY` and `WATER`, and the descriptive band can disagree with it until the bands are reviewed too. This is a different field from the `soil_relative_moisture_pct` proposed for the dashboard, which is reserved for measured references.
* **Soil trend:** at most one median is saved every 10 minutes, for 24 hours, and only a full 5-reading median. The median now, also from 5 readings, is compared with the newest saved one that is 1 hour to 80 minutes old. `DRYING` or `RISING` only for a change of at least 75 counts. That is about the most two 5-reading medians can differ by noise alone, so medians of 3 or 4 readings give no trend. The rate is reported in counts per hour.
* **Light exposure:** each valid light reading counts for the time since that sensor's previous reading, at most 20 seconds, so gaps are never filled in. Totals are kept in one-hour slots on the monotonic clock. The 24-hour total is the **last 24 complete hours**: it changes once an hour and never drops at an hour boundary. The current, partial hour is reported apart (`light_mlx_hours_this_hour`) and not judged. Calendar days would need a trusted wall clock, and the device must work offline. **Coverage** is the share of those 24 hours that readings cover. Below 80% the light verdict is `INSUFFICIENT_DATA`. Readings at the sensor's maximum are counted as saturated, which makes a total below target only a lower bound. Low-light days are counted over the last three such 24-hour periods once a target is set.
* **Ranges and times:** a valid value beyond the driver's range (soil above 4095 counts, light above 54,612,500 mlx) is counted and not used. The hub's wire checks already refuse such values, and the limits are tied to the driver constants at compile time. Only the monotonic time is used, so a reading is dropped (and counted) only when that time is 0.
* **Sensors:** each sensor is `NEVER_SEEN`, `OK`, `STALE` (no valid reading for 3 sampling intervals: 30 s for light, 180 s for soil) or `FAILING` (the last 3 readings invalid). A sensor that is not `OK` gives no advice of its own, and the other sensor's advice still goes out (`SOIL_ONLY`, `LIGHT_ONLY`). Those two codes take priority over `COLLECTING`, so the remaining sensor may itself still be collecting: the `light=` and `soil=` fields and notes always say so.
* **Advice:** one code from a fixed table (`plant_analysis_combine` in `include/analysis/plant_analysis.h`), plus one note each for light, soil and the trend. Moist soil is never a reason to water. Low light with soil at the moist reference is `LOW_LIGHT_SOIL_MOIST`: more water is unlikely to help. With the current settings, and both sensors working, a soil median from 353 to 500 gives `WATER` (it comes before `COLLECTING` in the table). Otherwise advice is `COLLECTING` until 80% of a complete 24 hours is covered (19.2 hours of readings, so about 19 to 20 hours after the hub starts; the v0.1.0 soak, which had no dry threshold, had 1,152 one-minute `COLLECTING` lines), and `UNCALIBRATED` after that, until a light target is set.
* **Timing:** an `advice` line goes out with the first heartbeat at or after each 60-second due time, so it can be up to one heartbeat (10 s) late, and the hub's wait is unchanged. If the clock read failed, the line says `advice=none reason=clock_unavailable` instead of advising, because every age would be wrong.
* **Restarts:** the analysis starts empty whenever the hub starts. Stored readings are not replayed, so after a restart the advice starts again from `NO_DATA`, `COLLECTING`, `SOIL_ONLY` or `LIGHT_ONLY`. Replay would need a REPLAYED label and is not built.

## Constraints and substitutions

* The breadboard is omitted by using keyed JST-SH and JST-PH cables.
* The Raspberry Pi connects to the BH1750 through an Adafruit 4397 cable.
* The BH1750 connects to the soil sensor through an Adafruit 4424 adapter cable.
* Both sensors share one I2C bus, which simplifies wiring but creates a shared failure point.
* The Raspberry Pi 3 Model B+ was selected because it has a soldered GPIO header and is easier to develop on than a smaller board.
* The light sensor measures lux rather than photosynthetically active radiation.
* The soil reading will be treated as a relative value calibrated for one plant and pot, not as a universal moisture percentage.
* Simulated and replayed readings will always be clearly labeled.
* **Monitoring interface exception (team agreement; Michael confirmed it in writing on PR #41, 2026-12-08 UTC):** Tailscale is allowed **only** for optional remote access to the read-only Cockpit dashboard, which is reachable over the team's private tailnet (and, since 2026-12-08, optionally the Pi's private LAN address; see below). The sensors, hub, storage and supervisor remain fully functional offline, with no network dependency. This is an explicit exception to the "LAN-only interface" wording, recorded in `CLAUDE.md` in the same limited terms; it is a team agreement, **not** instructor approval. There is no public exposure (no Funnel, no port forwarding, no wildcard listener), and the product unit stays network-free. Cockpit may also listen on the Pi's private LAN address, which `CLAUDE.md` already permits (Jesse's decision, 2026-12-08; Michael confirmed it in writing on PR #41, 2026-12-09 UTC: "I'm good with both local Wi-Fi and optional Tailscale access as long as the plant monitor works offline"); the product account is then blocked from Cockpit logins, so only the read-only viewer account can log in. See `deploy/cockpit/README.md`.

## Evaluation plan

The evaluation will include:

* Sample-to-storage latency under normal and high CPU load (defined below)
* CPU usage and memory usage for each process
* Missing or duplicated readings, using source sequence numbers and timestamps
* Sensor-process restart time after a process is killed
* Recovery after an interrupted log write
* Accuracy of the device’s light classification against manually recorded test conditions
* Consistency of daily light measurements when the sensor remains in the same location
* Differences in measured light exposure after moving the plant to brighter and darker locations
* System behavior when either sensor is disconnected
* A 48-hour unattended test using both live sensors

TODO(team): Set numerical targets and document the method used for each measurement.

### Sample-to-storage latency

The definition `plant-soak-report` and `EVALUATION.md` (section 3) use. For one record, latency is the hub's `CLOCK_MONOTONIC` time right after the successful `fdatasync` that covers it, minus the record's monotonic timestamp (taken by capture right after the measurement attempt completed). "Storage" means the stored stage in "Processing stages", not appended or written. After each successful sync, the hub logs the stored sequence range with that monotonic time, so the report can join it with `storage-dump` output.

* Both times must come from the same boot. Capture and the hub each log the boot ID at startup, and a record is measured only when both boot IDs match. `CLOCK_MONOTONIC` is shared by all processes in one boot, so the two values can be compared.
* A record with a missing (0) monotonic timestamp, or one that is never stored, gets no latency. It is counted and reported separately, never as 0.
* Batching alone allows up to about 60 seconds of latency (the hub flushes when the oldest buffered record is 59 seconds old, plus write and sync time), so the expected values are dominated by the batch policy, not by IPC.

### 48-hour test records

This was the plan for the 48-hour soak, which ran from 2026-12-04 to 12-06 (results in `EVALUATION.md`). Where it differs from the code, the code is authoritative: the hub logs its counters in every `heartbeat` line (every 10 seconds) and in `final_counts` at a clean stop, and capture logs `hub_counts` every 60 seconds. At the current rates, the planned totals for 48 hours are 17,280 light and 2,880 soil readings. Retry backoff, delays, and restarts can change how many are attempted, so a difference from these totals does not always mean readings were lost.

* **Readings:** every 60 seconds and at a clean shutdown, the hub logs these values for each sensor, using the names in "Processing stages": received, accepted, rejected, valid, and invalid readings, detected and possible gaps, the last source sequence number, and the time since the last reading. It also logs how many records are appended, written but not synchronized, and stored. Each capture process logs its sampled, socket-accepted, and dropped totals at the same times. These counters reset when a process restarts, so the final saved totals come from the stored records. A record counts as synced only after `fdatasync` succeeds.
* **Processes and memory:** every 60 seconds, a small test recorder looks for both capture processes, the hub, and the supervisor. For each one, it logs the PID, start time, state, current memory (`VmRSS`), peak memory (`VmHWM`), CPU time, and number of open files. It reports missing, duplicate, or leftover processes. The PID and start time together identify a process, because PIDs can be reused. Peak memory resets when a process restarts. If a value cannot be read, the recorder logs an error, never 0.
* **Restarts:** the supervisor logs every process start, exit status or signal, restart, and missed heartbeat. The recorder could miss a quick restart between checks. Because the recorder runs separately, it can still report that the supervisor has stopped.
* **Final report:** for each sensor, it shows the planned total, the attempts recorded by capture, and the saved valid and invalid readings. It counts attempts from capture's sample lines, because the counters reset. If any of those lines are missing, the attempt count is unknown. It lists missing and unknown periods, including at the start and end of the test. It checks all log files together, because `storage-dump` checks only one file at a time. It also reports any gaps in the recorder's own checks. The test saves both clocks (`CLOCK_REALTIME` and `CLOCK_MONOTONIC`) and the boot ID at its start and end. If the Pi reboots, the test is not counted as 48 hours of uninterrupted running.

The recorder and the report are written in C, like the rest of the project (decided December 2). Test output is saved in a new folder under the Pi's home folder, never in `/tmp`.

**Recorder (`plant-soak-recorder`, `src/soak/`).** It only observes. It never signals, restarts, or talks to the processes.

* **Finding processes:** it finds the processes by their command line in `/proc`: `plant-hub`, `plant-capture --sensor light`, `plant-capture --sensor soil`, and `plant-supervisor`. The supervisor is reported missing only with `--expect-supervisor`. A process of ours with an empty command line, such as an unreaped zombie, is logged as `unclassified`. If `/proc` cannot be listed, every role is `unknown`, never `missing`. The same applies to an absent role when some process's command line could not be read, because that process might be the one missing. While the supervisor starts a child (between `fork` and `exec`), the child still has the supervisor's command line, so a sample taken at that moment can briefly show `supervisor=duplicate`.
* **Values:** CPU time is `utime + stime` from `/proc/PID/stat`. The CPU share is computed only between two samples of the same process (same PID and start time). Memory is in kB from `/proc/PID/status`. Open files are the entries of `/proc/PID/fd`.
* **Cumulative event counts:** at each sample it reads the new bytes of the hub and capture text logs (`--hub-log`, `--light-log`, `--soil-log`). It logs how many lines carried each `event=` name, and the LIVE/SIMULATED/unlabeled split. These totals survive process restarts because the logs are appended to. It also adds up the processes' own counters across restarts: the hub's `heartbeat` and `final_counts` lines, and capture's `hub_counts` lines. A new run starts at `store_open` (hub) or `hub_sink_open` (capture). Counts after a run's last logged line, such as before a SIGKILL, are not in these totals, so with one writer per log the totals are lower bounds.
  * **When counter totals are not valid:** a counter that goes down with no start event, or two processes of the same role, can mean two writers are interleaving in one log. Their lines would look like restarts and be added twice. The recorder then stops trusting the totals: the `counters` line says `valid=0` for the rest of the soak, and the report must use the stored records instead. The line counts stay valid.
  * **Starting state of each log:** everything a log already held when the recorder started is counted too. Its size at that point is logged in the `start` line (`<source>_log_start_bytes`). Each soak should start the programs on new log files, opened for appending (`>>`).
  * **Replaced or cut logs:** a log that gets shorter or is replaced (new inode) is logged as `log_truncated` and read again from the start, so any old lines it still holds are counted again.
* **Format:** every line is `<DATA> proc=recorder event=<e> mono_ns=<ns> ...`, written to `recorder.log` in the new `--out-dir` folder. `DATA` is `SIMULATED` if `--simulated` was given or any followed log had a SIMULATED line. It is `LIVE` if the logs had only LIVE lines, and `UNKNOWN` before any labeled line was read. The logs are read at the start of each sample, so all of that sample's lines carry the same label.
* **Start, stop and schedule:** the `start` and `stop` lines record the boot ID and both clocks. The `stop` line also says whether the boot ID changed. The first sample is taken at startup, and the `sample` line is the recorder's heartbeat. Samples follow an absolute `CLOCK_MONOTONIC` schedule. A wakeup that is a whole interval or more late is logged as `late` with the number of missed samples.
* **Stopping:** SIGTERM and SIGINT are blocked and taken with `sigtimedwait`, so a stop is never lost between checking and waiting. A stop takes a final sample, logs `stop`, and exits 0. A failed log write exits 1. SIGHUP is ignored, so an SSH disconnect does not end the recorder. It still has to be started so the SSH session can close without taking it along (for example with `setsid`).
* **Tests during a soak:** `test_soak_linux` looks for its own `soaktest-*` program names, so running `make test` during a soak does not disturb the recorder, and a real soak does not disturb the test.

The hub logs its own boot ID at startup (`event=boot_id`), and capture logs it in its `hub_sink_open` line, so the report can check that every process ran in the recorder's boot.

**Report (`plant-soak-report`, `src/soak/report.c`).** It reads `recorder.log`, the hub and capture text logs, and the storage log files (given in sequence order), and writes one report to stdout. It only reads its inputs and sets no pass/fail limits. It exits 0 when every given input was read, 1 when an input or the output failed (the report is still written when it can be, and the failure is a finding), and 2 for a usage error.

* **Format:** every line is `<DATA> report=<section> key=value ...`. `DATA` is `LIVE`, `SIMULATED`, `MIXED` (both labels seen; also a finding), or `UNKNOWN`, from every input line and stored record. A value the inputs do not give is `unknown` or `none`, never 0. Lists (missing periods, lost readings, gaps, exits, recovery events) print at most 50 entries, but their totals always count everything.
* **Sections:** `inputs` (each file, its status and label counts), `run` (boot ID, both clocks, stop reason, and whether the run was uninterrupted), `recorder` (its samples against the expected number, the largest spacing, gaps over 1.5 intervals, late wakeups, its own errors), `process` and `instance` (per role: statuses, restarts, missing periods, and for each PID and start time its CPU, memory, peak memory and open files), `runs` and `exit` (hub and capture starts and exits), `storage` and `recovery` (record counts, bad records, tail bytes, sequence breaks, START records, and every `store_recovery` line), `readings` and `losses` (per sensor, below), `latency`, `counts` (the recorder's last counter validity), `cross_check` (hub `accepted` lines against stored records), `finding`, and `summary`.
* **Readings:** planned is the number of sampling intervals that start in the recorder's window, so a partial last interval counts (`--light-interval-s`, `--soil-interval-s`, default 10 and 60; exactly 48 hours gives 17,280 and 2,880). Attempts are capture's `sample` lines, and are unknown if the capture log is missing or a run's `seq` skips. Each sample is joined to a stored record by the monotonic time and the source sequence number, which capture writes into both. A sample with no record is `lost` only if it was taken before the hub's last sync and every hub run has logged its exit; otherwise it is `unknown` (it may still have been in flight). The join needs both the capture log and the storage files: if either is missing or could not be read whole, the join, the losses and the latency are `unknown`, never 0. The three loss classes in "Finding missing readings" are reported separately and never added: detected gaps (source numbers that skip within a run, or a new run whose first saved number is above 1), possible gaps (capture restarts, START records after the first, and the hub's `possible_gap` lines), and time gaps over 1.5 intervals with an estimate of the readings missing. A capture restart is seen from the source numbers (they repeat or go down) or from a `hub_sink_open` line between two stored readings, and is counted at least once for each extra run in the capture log. The first reading after a later START only sets a starting point. The unknown periods at the start and end are measured from the recorder's start and stop.
* **Boot check:** a sensor's capture times are compared with the hub's and the recorder's only if the hub and that capture logged the recorder's boot ID in every run. For the hub, that means every run that opened storage: a hub refused before it logs its boot ID (for example by a held lock) stores nothing, and is reported as a `hub_start_without_boot_id` finding instead. If any ID differs, the run was interrupted by a reboot and those values are `unknown` with `reason=boot`. If an ID was not logged, they are `unknown` with `reason=boot_id_missing`. Without readable storage, latency is `unknown` with `reason=no_store`. The recorder's own `UNKNOWN` label (written before it has read a labeled line) is counted apart from lines with no label.
* **Recovery:** a skipped middle record stays in the file, so the last `store_recovery` line's `skipped_records` should equal the bad records the report reads now. A difference is a finding.
* **Latency:** as defined in "Sample-to-storage latency": for each stored record, the time of the earliest `store_sync` line at or after the record's monotonic time whose sequence range holds it, minus that time. The report gives the number measured, records with no time, records no sync covers, and the minimum, nearest-rank median and 95th percentile, maximum, and mean, per sensor.

Before the 48-hour test, the team sets its pass/fail limits and does a 30- to 60-minute practice run. The practice run includes stopping processes on purpose, checking that the resulting gaps are reported or marked unknown, and confirming that everything keeps running after SSH disconnects. Planned failures are reported separately from the normal 48-hour run.

## Ownership map

* **Jesse:** `src/sensors/` and I2C capture
* **Michael:** `src/storage/` and `src/analysis/`
* **Shared and reviewed by both:** supervisor, interface, tests, and documentation

Ownership means first authorship and defense responsibility, not exclusivity.

## AI-use plan

Claude Code may help us plan components, understand Linux and I2C APIs, review changes, and develop tests. It will not run on the device or make decisions for the product. The product source will not contain an external network client or connect to an AI service.

We will check Claude Code's work in these ways:

* **Evidence before acceptance:** A change is accepted only after the build, tests, and applicable sanitizer checks pass, with the actual command output shown.
* **Fresh-context review:** Each milestone diff is reviewed by a Claude Code agent that did not write it, and the findings are recorded under `docs/reviews/`.
* **Partner review:** The partner who did not write a change reviews it before it is merged.
* **Prompt logs:** Each partner keeps a `PROMPTLOG.md` in `promptlogs/` with annotated episodes, including revised plans and agent-introduced bugs we caught.
* **Raw transcripts:** At every milestone M1-M5, each partner copies their raw `.jsonl` session files into `transcripts/` without editing them.
