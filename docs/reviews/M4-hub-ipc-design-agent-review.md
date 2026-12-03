# M4 hub and IPC design: fresh-context agent review findings

- **Reviewer:** a fresh-context Claude Code subagent. It did not write the
  design and started with no context from the authoring session. It did not
  open the transcripts, prompt logs, or any Claude session files.
- **Date:** 2026-11-30.
- **Scope:** draft PR #21 into `main`, base
  `cacbf9e913201c8fe23199c6f41e54c613cef0c3`, head
  `bdb0c96db7c64b2ef9d92bd1680a8e5271892fa0`. The design commit is `f27061a`,
  which changes only `docs/design.md`. `bdb0c96` only adds a raw transcript,
  which was not read. All of `docs/design.md` at head was reviewed and compared
  with the existing code, tests, and reviews.
- **Verdict: changes recommended before coding.** The architecture is sound
  and simple enough to build. There are no high-severity findings, 4 medium,
  9 low, and 4 nits. The medium findings need short text changes, not a
  redesign. All of them can be fixed within the current plan, with no
  acknowledgements, queue, or record-format change.
- **Human review:** Jesse's review and Michael's approval are **PENDING**.
  This agent review does not replace either one.

Section and line numbers refer to `docs/design.md` at head. "Ran" means the
reviewer ran a small test on macOS. "Reasoned" means the reviewer worked it out
without running anything.

## Findings

### Medium

| ID | Where | Problem | Failure scenario | Smallest fix |
|---|---|---|---|---|
| M1 | Finding missing readings, 106, 109, 113 | **A capture restart can hide a lost reading, but it is not always reported as a possible gap.** A START record always marks a possible gap (111). A capture restart is flagged only if the new run's first saved number is above 1, the numbers jump, or the time gap is long enough. The stored record has no connection or run ID (`include/storage/record.h:42-53`), so the report cannot recover this later. The example in "Limits" uses two quick restarts, but one is enough. | **(a)** Light reading 100 is saved at 0 s. Reading 101 is taken at 10 s, but capture crashes before sending it. The new run saves reading 1 at 11 s. The restart is visible, but the new run starts at 1 and the gap is 11 s (limit 15 s), so nothing is flagged. Soil has the same problem: reading 10 is saved at 0 s, 11 is lost at 60 s, and the new run saves 1 at 70 s (limit 90 s). **(b)** Light reading 1 is saved at 0 s. The new run's reading 1 is lost at 1 s, and its reading 2 is saved at 11 s. The numbers go 1, 2, so even the restart is hidden. (Reasoned; the stated rules were also applied to these values in a short script.) | Treat every known capture restart as a possible gap of unknown size, as START already is. Have the hub log each new sensor connection with its first source number. If the report cannot tell a reconnect from a restart, it marks a possible gap, **even when the numbers are consecutive**. Say that one restart can hide a loss. No new field or protocol is needed. |
| M2 | What we reuse, 59; Capture behavior, 77; Hub behavior, 100; 48-hour test records, 273-275 | **The design does not say where text logs go or what happens if writing one fails.** This is still open in `M3-step1-capture-core.md` (decision 6). "Keeps running" covers a failed send, but not a failed log write. Today, the sample line is written before the reading is stored, and a failed write is returned as an error (`src/capture_store.c:292-295`). That stops capture (`src/sensors/capture.c:481-485`). Non-blocking sockets do not stop a write to a blocked stdout pipe from blocking either process. | Capture's stdout is a pipe through SSH. SSH disconnects and the reader exits, so the next write fails with `EPIPE`. If the new sink follows `capture_store`, capture exits even though the hub is working. M3 hardware run `cap-sigpipe` showed this exit (`M3-capture-storage-hardware-results.md:94`). If the reader is only stopped, a full pipe can block the process and its heartbeats. The hub has no SIGPIPE rule: today's handling is private to `src/capture_main.c:29-40`. With the default action, a closed log pipe would kill the hub without flushing its buffered records. | Say that 48-hour logs go directly to files, not through an SSH terminal or pipe. Choose one rule for failed log writes in both programs. The simplest choice is today's rule: a failed log write is fatal, and the hub still tries to flush and close storage. Report the error on stderr if possible. Say that both programs ignore SIGPIPE, and that the test is started so an SSH hangup does not stop it. |
| M3 | Hub behavior, 96-100; Finding missing readings, 113; Evaluation, 251; 48-hour test records, 268-271 | **Log events are not required to have times.** Sample and heartbeat lines have them, but existing storage lines do not (`src/capture_store.c:75-80`, `128-135`). The M3 hardware results list this as a limit (`M3-capture-storage-hardware-results.md:63`). If new code copies this format, events cannot be matched to time gaps, and the planned sample-to-storage latency cannot be measured. | The report finds a 70 s light gap, and the hub log shows a disconnect and a rejected message with no times. Nobody can tell whether they happened during the gap. A `synced` line without a time also cannot show when records reached storage. | Require `CLOCK_MONOTONIC` in nanoseconds on every event and status line from capture, the hub, the supervisor, and the recorder. If the clock read fails, log the error instead of a time. Log the sequence range when each batch finishes syncing. Log the boot ID at each start. |
| M4 | Socket and messages, 69; Hub behavior, 97; What we reuse, 62; Build order, 125 | **`ppoll` with the existing signal code does not close the stop-signal race. It also conflicts with the plan to test on a Mac.** The existing code installs handlers but never blocks SIGTERM or SIGINT (`src/sensors/capture_linux.c:176-196`). `ppoll` helps only if the signals stay blocked while the hub checks the stop flag and `ppoll` unblocks them while it waits. `SOCK_SEQPACKET` was rejected partly so tests can run on a Mac, but macOS does not provide `ppoll`. | SIGTERM arrives after the hub checks the stop flag but before `ppoll` starts. The handler runs, then `ppoll` sleeps, so the hub can keep running until its next wakeup (up to 10 s). Separately, the hub event-loop tests will not compile on a Mac. **Ran:** a small program using `ppoll` did not compile, but one using `pselect` did. Creating a Unix-domain `SOCK_SEQPACKET` socket failed with `Protocol not supported`. | Block SIGTERM and SIGINT before the first stop check, then use a wait mask that unblocks both. Use POSIX `pselect` (the connection limit keeps the descriptor count small; also check that each one is below `FD_SETSIZE`). Or keep `ppoll` and say that event-loop tests run only on Linux. On glibc, `ppoll` should also need `_GNU_SOURCE` (reasoned, not compiled). |

### Low

| ID | Where | Problem | Failure scenario | Smallest fix |
|---|---|---|---|---|
| L1 | Hub behavior, 96 | **The 59-second flush does not say which call to use.** At 59 s, `storage_log_flush_if_due` does nothing, because its limit is 60 s (`src/storage/log_writer.c:260-264`, `307-314`). `capture_store` avoids this by passing a later time (`src/capture_store.c:171-184`). | The hub wakes at 59 s and calls `storage_log_flush_if_due` with the current time. Nothing is flushed, so its next timeout is 0, and it uses a full CPU core until 60 s. **Ran:** a SIMULATED call at 59 s returned OK and left the record buffered. | Say that at 59 s the hub calls `storage_log_flush`, using `oldest_buffered_ns` to choose the time. |
| L2 | Hub behavior, 92 | **The connection limit has no value or rule for when it is reached.** | If the hub is full and keeps watching the listener without accepting, a waiting connection can wake it repeatedly (reasoned). If it stops watching the listener, a new capture process can connect and send, but the hub never reads the message. Capture counts it as sent and logs no drop. **Ran:** a 48-byte send before `accept` succeeded on macOS. | Set a small limit, such as 8 active connections. At the limit, accept the extra connection, log it, and close it immediately. Keep one descriptor available for this. If `accept` fails because no descriptors are available (`EMFILE` or `ENFILE`), log it and stop watching the listener until the next heartbeat, so the hub does not spin. |
| L3 | Hub behavior, 94, 97 | **The lock type and shutdown order are not stated.** If the lock is just a file that must not already exist, a crash leaves it behind. Deleting a normal lock file can also let two hubs lock different files. | **(a)** After a power loss, the leftover file stops every new hub from starting. **(b)** On shutdown, hub A releases its lock before removing the socket. Hub B starts and creates a new socket, and then A deletes it. Capture can no longer reach B. | Use a lock that the kernel releases when the process exits, such as a non-blocking `flock`. Keep the descriptor open with close-on-exec, and never delete the lock file. On shutdown, remove the socket **before** releasing the lock. |
| L4 | Hub behavior, 98 | **The design does not say how to find the unsaved sequence range.** This should also settle deferred finding 6 in `M3-storage-log-agent-review.md`. If an append fills the batch and its flush fails, the append returns `OS_ERROR` even though it accepted the record (`src/storage/log_writer.c:291-303`). | The hub treats that append as rejected and leaves the newest record out of the reported range. **Ran (SIMULATED):** `fdatasync` was made to fail when a 32-record batch filled. Append returned `OS_ERROR`, with `next_sequence=34` and 32 records still buffered, so the correct range is 2-33. Both values stayed the same after close. | After a failed write or sync, report `next_sequence - buffered_records` through `next_sequence - 1`. Log any other append error as a rejected record. Close the writer before exiting. |
| L5 | 48-hour test records, 271 | **The start and end times do not name a clock, and it is unclear whether the boot ID is saved at both ends.** Gaps use monotonic time, so wall-clock times alone cannot measure the time before the first reading or after the last one. Wall time is normally untrusted offline (193). | The last light reading is saved 40 s before the test ends. The test saved only wall-clock times, so that gap cannot be compared safely with the monotonic reading times. If the boot ID is saved only at the start, a reboot also cannot be confirmed from the test data. | Save both clocks and the boot ID at the start and end of the test. |
| L6 | 48-hour test records, 266, 271 | **"Expected count" is not defined.** 17,280 and 2,880 are planned totals, but backoff changes how many readings are attempted. With the proposed limit of 8 periods, a failing sensor waits up to 80 s for light or 8 minutes for soil (`include/sensors/capture.h:66-70`). | The light sensor is unplugged for an hour. A fixed total of 17,280 makes the readings skipped during backoff look like transport or storage losses. | Call these planned totals. Report attempts recorded by capture separately, using its sample lines because the counters reset. If those lines are missing, say the attempt count is unknown. Do not call every difference from the planned total a lost reading. |
| L7 | Hub behavior, 91, 94-95; Files and retention, 195-197; Recovery, 213-220 | **Recovery does not keep LIVE and SIMULATED files separate.** Both types count toward one folder's size limit, and recovery chooses the file with the highest sequence number, whatever its label. The writer will not let one log change between LIVE and SIMULATED (`src/storage/log_writer.c:124-125`). Using a new folder for each run avoids this only until recovery is built. | A folder has a LIVE log ending at 100 and a SIMULATED log ending at 500. LIVE recovery chooses the SIMULATED file. It could repair the wrong file, use its last number for the LIVE run, or be refused by the writer. | Use separate folders. Refuse to start in a folder with logs of the other type **before** recovery changes anything. |
| L8 | Capture behavior, 75-80; Build order, 119-123; Recovery and supervisor plan | **Capture can take up to one full tick to stop, but the design does not mention this.** If a stop arrives just before capture sleeps, it waits for the next tick (`include/sensors/capture.h:46-51`, `src/sensors/capture.c:497-503`). `M3-step1-capture-core.md` finding 5 left this for the future program. `ppoll` in the hub does not change it. | A planned stop waits only 5 s before sending SIGKILL. Capture could have stopped cleanly at its next 10 s tick, but it is killed first. Its final sent and dropped totals are lost, and the test has an avoidable unclean exit. | Keep `capture_run` unchanged, and say that a stop can take up to one tick plus any work still in progress. At the 10 s rate, planned stops should wait longer than 10 s, for example 15 s, before SIGKILL. |
| L9 | Failure-mode table, 142-144 | **A stuck hub is not covered.** A failed connection or send finds a stopped hub or a full socket. If the hub is stuck but its socket is open, sends can still succeed until the socket is full. | The hub gets stuck during disk I/O. Capture keeps counting messages as sent, but the hub never saves them. When the supervisor kills the hub, all unread messages are lost. The table row does not detect this before the socket fills. | Add a hub crash or hang row. Detect it by exit status or missed heartbeats, then let the supervisor restart the hub. Require recovery, a START record, and a possible-gap report. Use the exit status or signal and restart log as evidence. Until the supervisor exists, say that a stuck hub may go undetected until the socket fills. |

### Nits

| ID | Where | Problem | Failure scenario | Smallest fix |
|---|---|---|---|---|
| N1 | Architecture, 11 vs. Storage, 189; Timestamps, 183 vs. START | Line 11 says analysis results are stored, but line 189 says only raw readings are stored. Line 183 says the hub never takes timestamps, but the hub must timestamp its own START record, as `capture_store` does today (`src/capture_store.c:243-255`). | One partner adds analysis records, or leaves START without timestamps. | Change line 11 to "stores raw readings and calculates analysis results." Limit line 183 to sensor readings, and say that the hub timestamps START. |
| N2 | Architecture, 46 | This says the restart rules are still undecided, but `capture_run` already uses proposed rules for backoff and reinitialization (`src/sensors/capture.c:301-323`). They are still open in `M3-step1-capture-core.md` (decision 5). Keeping `capture_run` unchanged also keeps these rules. | One partner thinks these rules have not been built, while the other treats the proposed values as final. | Name the current proposal: a limit of 8 periods, with reinitialization after a transport failure or 3 rejected readings. Ask both partners to confirm it. |
| N3 | Mechanism mapping, 134 vs. 147 and 241 | Line 134 says a stuck read cannot stop the other capture process. Separate processes protect against a crash, but the sensors still share one I2C bus. | A fault holds the bus and both sensors fail, but line 134 says they cannot affect each other. | Say that separate processes contain crashes, but a bus fault can still stop both sensors. |
| N4 | Hub behavior, 94 | Only the hub is told to refuse a socket path that is too long. Capture fills in the same fixed-size address. **Ran:** `sun_path` is 104 bytes on macOS. Linux normally uses 108, but this was not run. | Capture shortens a long path and tries to connect to the wrong one. | Have both programs reject a path that does not fit in `sun_path`, including its ending zero byte. |

## Checked and found sound

### Capture and messages

- **`capture_run` can stay unchanged.** After a dropped reading, the new sink
  logs the drop and returns 0. Its heartbeat callback can write the 60-second
  totals, and the final totals can be written after `capture_run` returns.
  Letting capture use either `--store-dir` or `--hub-socket` needs only a
  command-line change. The current parser requires `--store-dir`.
- **The message checks match the records that capture creates.** Valid records
  have no error details. Failed readings keep their stage, and can also have an
  I2C error or a rejected soil value. An OK I2C status with a `HW_ID` or
  `RANGE` stage is allowed. Unusual errno values are stored as `0xFFFF`, and
  missing timestamps as 0 with a flag. Source numbers start at 1. The hub
  rejects START messages from senders. These checks also settle the earlier
  question of who enforces the VALID error-field rule. The hub creates START
  itself, using existing code that sets bytes 32-39 to 0.
- **Reusing the Linux code is possible.** As written, linking
  `capture_linux.c` also requires the I2C code, because it refers to
  `i2c_linux_open`. The hub never has to call it, and no split is needed for
  correctness.

### Sockets and storage

- **Streams and retries:** combining stream data into 48-byte messages is
  correct. Dropping a reading on `EAGAIN` avoids a queue. Capture retries only
  when no bytes were sent, so a retry cannot create a duplicate. It never
  resends a partial message, and the design correctly says a successful send
  does not prove the reading was saved.
- **Final data and reconnects:** reading existing connections before accepting
  new ones is the right order. For a new connection to be treated as the second
  sender, the old one must close between the read and accept steps. Capture
  also takes a sensor reading before it reconnects, so no extra machinery is
  needed. **Ran:** on macOS, the receiver read all 48 bytes before
  end-of-file. After it closed, the next send returned `EPIPE` with SIGPIPE
  ignored, so no bytes were sent.
- **Connection failures:** capture drops the reading and tries again at the
  next reading. This covers the macOS full-queue result, `ECONNREFUSED`
  (**ran**). Linux is expected to return `EAGAIN` (reasoned, not run).
- **Bad senders:** closing only the bad connection keeps the other sensor
  working. A rejected reading can still be counted as sent, so the hub's
  rejection count and log are needed.
- **Writer rules:** START can be appended and flushed before readings are
  accepted. Starting a run in a folder with an old log fails until recovery is
  built, as the design says. Errors stop further writes, and a clean close
  flushes any buffered records. The 59-second target leaves time before the
  deadline, and the design correctly says a slow disk write can still miss it.

### Missing readings and the 48-hour test

- **Missing readings within one capture run:** a missing source number is
  found when a later reading is saved, including after a reconnect. The time
  check covers skipped attempts. The checks overlap, so it is correct not to
  add their counts together.
- **Restarts and reboots:** after a crash, reusing unsaved hub sequence numbers
  does not break the checks, because each sensor's source numbers are checked
  separately. The design correctly marks START, different boots, and missing
  timestamps as possible or unknown gaps. Findings M1 and L5 add the missing
  capture-restart and test-end rules.
- **Test totals:** 48 hours is 17,280 light readings (360 per hour) and 2,880
  soil readings (60 per hour). With one START record, the log is 967,728 bytes,
  below the 1 MiB limit. A UTC date change or a restart can still create another
  file. Counters reset on restart, so using saved records for the final totals
  is correct. The report can combine files, while `storage-dump` checks one
  file at a time.
- **Process records:** the planned checks for PID, start time, state, memory,
  CPU time, and open files cover what the team needs. The recorder can also
  show that the supervisor stopped, and it reports gaps in its own checks.
  Separate restart logs cover restarts between its checks.

### Team rules and build order

- **Rules:** only local sockets are used. The LIVE and SIMULATED checks,
  startup heartbeat, private folder, and clean-exit plan fit the rules. Python
  only observes and reports. Tests move before the old code is removed, and
  ownership and review follow the team rules.
- **Build order:** the steps make sense. Recovery comes before automatic hub
  restarts, and the test tools come before the practice run. Until recovery is
  built, a replacement hub needs a new folder and socket path. Use a fake
  listener to test reconnecting in step 3. Test a real hub restart on the same
  path after recovery is built in step 5.

## Not verified

- **No product code was built or run.** This change is documentation only, and
  the hub, sink, recovery, supervisor, recorder, and report do not exist yet.
  The full test suite, ASan, and Valgrind were not run.
- **Socket tests ran only on macOS.** They do not prove how Linux behaves. Not
  checked on Linux: a full connection queue, socket buffer capacity, `EAGAIN`,
  partial sends, `EPIPE`, stop signals, locking, and reconnect timing.
- **No hardware was used.** No SSH, Raspberry Pi, I2C device, live sensor, SD
  card, or power-loss test was used. I2C bus failures, slow disk writes, and
  data surviving a failed `fdatasync` were not tested.
- **The test data was limited.** One test ran the real log writer with
  SIMULATED records and made `fdatasync` fail. The restart examples use made-up
  values, not sensor readings. All test files stayed in a scratch folder outside
  the repository.
- **The supervisor and recovery designs are incomplete.** The review did not
  check an unfinished heartbeat format, every type of file damage, or file
  rotation and retention code that does not exist yet.

## Resolution

**Updated 2026-11-30.** Michael asked for the design issues to be fixed. The
findings above are unchanged and describe the design at `bdb0c96`. **Every
change below is proposed and pending Jesse's review.** No code has changed, and
the changes have not had a second fresh-context review.

| ID | Change in `docs/design.md` | Status |
|---|---|---|
| M1 | Every known capture restart, and any reconnect that might be a restart, is a possible gap. The hub logs each new sensor connection and its first source number. The limits say that one restart can hide a loss. | Updated, pending Jesse |
| M2 | Test logs go directly to files. Both programs ignore SIGPIPE, and a failed text log write stops the program. The hub still tries to save its storage log first. An SSH disconnect must not stop the test. | Updated, pending Jesse |
| M3 | Every event and status line has a monotonic time or the clock error. Programs log the boot ID at startup, and the hub logs the range saved by each sync. While making this change, we also noted that capture's heartbeat line has only its scheduled time and its exit line has no time. Both need a small code update later. | Updated, pending Jesse |
| M4 | The hub uses `pselect`. Stop signals are blocked except during the wait, and descriptors must be below `FD_SETSIZE`. | Updated, pending Jesse |
| L1 | The hub calls `storage_log_flush` at 59 seconds. | Updated, pending Jesse |
| L2 | Up to 8 connections. Extra ones are accepted, logged, and closed. If no descriptors are available, the hub waits until the next heartbeat. The suggested spare descriptor was left out to keep this simple. | Updated without the spare descriptor, pending Jesse |
| L3 | Uses `flock` with close-on-exec and never deletes the lock file. The socket is removed before the lock is released. | Updated, pending Jesse |
| L4 | States the exact range that may not be saved. This also covers storage review finding 6. | Updated, pending Jesse |
| L5 | Both clocks and the boot ID are saved at the start and end of the test. | Updated, pending Jesse |
| L6 | Planned totals are reported separately from attempts. Attempts are unknown if any sample lines are missing. | Updated, pending Jesse |
| L7 | Live and simulated logs use separate folders. Mixed folders are refused before any log files or the socket change. | Updated, pending Jesse |
| L8 | Explains how long capture can take to stop. At the proposed rate, planned stops wait 15 seconds before SIGKILL. | Updated, pending Jesse |
| L9 | Adds a crash or stuck-hub row, and the limit until the supervisor exists. | Updated, pending Jesse |
| N1 | Only raw readings are stored, and the hub takes timestamps only for START. | Updated, pending Jesse |
| N2 | Lists the retry rules that `capture_run` already uses. | Rules listed; **both partners still need to confirm them** |
| N3 | Says that a bus fault can stop both sensors. | Updated, pending Jesse |
| N4 | Both programs refuse a socket path that is too long. | Updated, pending Jesse |

### Review checklist

- [x] Fresh-context agent review of the original design
- [x] Design updated for the findings (N2 still needs both partners to confirm)
- [ ] Jesse's review of the updated design and the choices above
- [ ] Both partners confirm the open questions in PR #21, including N2
- [ ] Michael's final approval to merge

This agent review does not replace Jesse's review or Michael's approval. Hub
coding has not started.
