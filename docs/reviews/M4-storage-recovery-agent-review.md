# M4 storage recovery: fresh-context agent review

**Change reviewed:** storage recovery and hub restart on an existing log (`include/storage/recovery.h`, `src/storage/recovery.c`, `tests/test_storage_recovery.c`, the hub core's `hub_open`, the writer's syscall table and status names, `test_hub`, `test_hub_linux`, `Makefile`, `docs/design.md`). This is step 5 of "Build and test order" in `docs/design.md`.

**Reviewer:** a fresh-context Claude Code subagent with no session history. It received only the requirements, the file list, the safety rules (never open `/dev/i2c-*`, never run `plant-capture` or `sensor-diag`, work only in new folders it creates) and read-only instructions. It built and ran in its own copies, never in the worktree.

**Date:** 2026-12-02. **Machines:** Michael's Mac (portable targets) and the project Raspberry Pi 3 B+ (`make`, `make test`, `make asan`, `make memcheck` in its own new folder).

This agent review does not replace Jesse's review.

## Verdict

Approve with fixes. No blockers. Two should-fix items and four nits.

## Findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| S1 | The old `test_open_failure` was the only test of `hub_open`'s `op=open` branch, where the writer's open fails after recovery succeeds. Its new version (a missing folder) fails inside recovery instead. A mutant that ignores a writer-open failure survived `test_hub` and `test_hub_linux`. | **Fixed.** The new `test_writer_open_failure` makes the folder `fsync` fail with `EIO`, so recovery succeeds and the writer's open fails at `SYNC_DIR`. It asserts `op=open`, no `store_open` line and no write. The missing-folder test is kept for the `op=recover` path. |
| S2 | `store_recovery` printed `damaged_end_offset` on refusals where the scan had stopped early. For example, `OUT_OF_PLACE` showed `damaged_end_offset=192` for a whole record with the wrong sequence. That puts something in the log that was not found. | **Fixed.** The offset is printed only when the scan finished: on `OK`, `DAMAGE_TOO_LONG` and `NO_VALID_RECORD`. Otherwise it is `none`. `test_restart_refused` now asserts `damaged_end_offset=none` for that case. It failed before the fix. |
| N1 | The comment on `test_syscall_failures` said failures "never cut the file unsynced". The `fdatasync` failure case runs after a successful `ftruncate`. | **Fixed.** The comment now describes each case. The test asserts the file is cut but reported as `removed_bytes=0`, and that the next recovery finds a clean file and syncs it. |
| N2 | The docs implied that recovery's sync makes earlier written records durable even after an earlier `fdatasync` error. Linux may drop those pages after an `EIO`. | **Fixed in the docs.** `docs/design.md` ("Recovery") and `recovery.h` now say that the guarantee covers a crash or kill, not a prior sync failure. After a sync failure, the hub's logged unsaved range stays unknown. |
| N3 | Recovery reads one 48-byte record per `pread`, and the first heartbeat comes after recovery. A very large log could delay the heartbeat, which must come within 60 s of startup. | **Measured on the Pi, kept as is.** `plant-hub --simulated` was started on synthetic `SIMULATED-` logs and timed from launch to its `listening` line (warm page cache; cold cache not measured, because dropping caches needs sudo). 20,000 records (about one 48-hour soak): 0.20 s. 200,000 records: 1.78 s. 1,000,000 records (48 MB, about 100 days): 8.8 s. That is about 9 µs a record, so the 60 s limit would be reached near 6.8 million records. Rotation (1 MiB files) will cap this. |
| N4 | The START-failure return in `hub_open` dropped earlier text-log statuses, unlike its neighbours. | **Fixed.** It now uses `worse(st, …)`. |

## Found after the review

| # | Finding | Handling |
|---|---|---|
| F1 | Found while timing N3, not by the reviewer. `hub_open` has no clock. Every line it wrote (`store_recovery`, `store_open`, the START `store_sync` and the first `heartbeat`) carried the monotonic time read before recovery, so on a long log they claimed times up to seconds before they were written. | **Fixed.** `hub_start` takes an optional monotonic clock, and `hub_open` reads it once recovery returns. `plant-hub` passes its real clock. The START record keeps the clocks read at startup. The new `test_restart_time_after_recovery` checks that every line from `store_recovery` on carries the later time. It failed before the fix. **Not seen by the fresh-context reviewer; Jesse, please review it.** |

## What the reviewer verified

- **Recovery logic:** truncation stops at the end of the last valid record. The 1,583-byte bound passes at the limit and refuses one byte more. The next sequence matches the writer's `check_tail`. Overflow is guarded. Every refusal returns before any `ftruncate` or `fdatasync`.
- **Error paths:** `EINTR` and short reads are retried, every error carries its stage and errno, and no descriptor leaks (checked by count in each recovery test).
- **Changed tests:** `test_restart_same_folder` lost no coverage. Its old refusal checks moved to `test_restart_refused_log`, which also checks the file is byte-for-byte unchanged.
- **`test_restart_after_kill` is deterministic:** records stay in the writer's user-space batch, so SIGKILL reliably loses them.
- **Commands on the Pi** (before the fixes above): `make` passed. `make test`, `make asan` and `make memcheck` all exited 0 with 19 suites passing. Valgrind reported 0 errors.
- **Mutant M1** (ignore a writer-open failure) survived, which is S1.

## Re-checks after the fixes

- **Mac:** `test_storage_recovery` passes. `test_hub` passes up to `test_text_log_failure`, which needs Linux `/dev/full`; every recovery test runs before that point.
- **Pi:** **not yet re-run.** The Pi stopped answering SSH ("No route to host") during the review. The full Pi checks, the mutation re-run and the live restart test are still to do.
