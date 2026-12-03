# M4 capture socket sink: fresh-context agent review

**Change reviewed:** the capture socket sink and `--hub-socket` (`include/capture_socket.h`, `src/capture_socket.c`, `src/capture_socket_sys.h`, `tests/test_capture_socket.c`, `capture_args`, `capture_main.c`, `Makefile`). This is step 3 of "Build and test order" in `docs/design.md`.

**Reviewer:** a fresh-context Claude Code subagent. It had no session history. It received only the requirements, the file list, the safety rules for this desktop (never open `/dev/i2c-*`, never run `plant-capture` on a real bus), and read-only instructions. It built and ran in its own temporary copy, never in the worktree.

**Date:** 2026-12-02. **Machine:** Jesse's Ubuntu desktop (x86-64, Linux 7.0.0-44-generic, GCC 15.2.0, Valgrind 3.26.0), **not the Pi**.

This agent review does not replace Michael's review.

## Verdict

No blockers. Four should-fix items and six nits.

## Findings and how each was handled

| # | Finding | Handling |
|---|---|---|
| S1 | `docs/design.md` "Socket and messages" says capture does not change `SO_SNDBUF` by default. The code requests 4096 bytes in production. | **Not changed here, raised for Michael.** Jesse asked for a small production `SO_SNDBUF` request, logging both the requested and the actual size, when approving this plan. The design text is in Michael's #21, so the draft PR asks him to update that sentence. The reviewer re-measured on the desktop and matched the header: request 4096 gives 8192 actual and 11 accepted sends of 48 bytes, the default gives 212992 and 278, and request 1 gives 4608 and 6. It still has to be measured on the Pi. |
| S2 | No test checked close-on-exec. Removing `FD_CLOEXEC` passed the tests, and removing `O_NONBLOCK` made the test hang instead of fail. | **Fixed.** `test_send_received` now checks that the real connected descriptor has `O_NONBLOCK` and `FD_CLOEXEC`. Re-checked: removing `FD_CLOEXEC` now fails that assertion. |
| S3 | On macOS (no `MSG_NOSIGNAL`), the test binary does not ignore SIGPIPE, so a send to a closed peer could kill it. | **Changed in the sink, unverified.** `real_set_flags` now sets `SO_NOSIGPIPE` when `MSG_NOSIGNAL` is missing and `SO_NOSIGPIPE` exists. On Linux, where `MSG_NOSIGNAL` exists, the preprocessor removes this branch. So it has **not been compiled or tested** on Jesse's desktop, and nobody has built it on macOS yet. The SIGPIPE risk and this fix both come from reading the code only. |
| S4 | `test_send_before_log` would also pass if the log line were written first and the send happened anyway. | **Fixed.** The new `test_send_order` records, inside the scripted `send()`, how many sample lines the log already holds. It checks that the count is still zero at the first send and at a reconnect-and-resend. Re-checked: a version that writes the sample line before sending fails `test_send_order`. |
| N1 | `socket()` then `fcntl()` is not atomic, unlike `SOCK_NONBLOCK\|SOCK_CLOEXEC`. | Kept. The process is single-threaded and never calls exec, and the portable form also works on macOS. |
| N2 | `hub_sink_open` prints `path=%s` without escaping. | Kept, noted for later. The path comes from the operator's own argument. |
| N3 | Transport lines are written after the sample line but carry earlier `mono_ns` values. | Intentional, and documented in `capture_socket.h`: the agreed order is send first, then the text log. Log tools should order lines by `mono_ns`. |
| N4 | `resends` counts reconnect attempts, including ones that fail. | Kept. The header defines it as "reconnect-and-resend attempts". |
| N5 | `close_fd` could return 0 if a fake `close` failed without setting errno. | Only a broken fake can do this. The real `close` always sets errno. |
| N6 | No test makes the periodic `hub_counts` write fail, or makes the heartbeat clock read fail. | Left as known gaps. A text-log failure is already tested through the sample and heartbeat lines. |

## What the reviewer verified

- **Per-reading bound:** at most two connects and two sends. A resend happens only after `send() == -1` with `EPIPE`, `ECONNRESET` or `ENOTCONN`.
- **Incomplete connects:** `EINPROGRESS`, `EALREADY`, `EAGAIN` and `EINTR` always close the descriptor. Nothing is sent on an unconfirmed connection.
- **errno** is read right after each call.
- **Descriptors:** no leaks and no double closes. `valgrind --track-fds=yes` showed only the 3 inherited descriptors.
- **Counters** satisfy `sampled == socket_accepted + dropped` even when the text log fails.
- **Encoding** goes only through `wire_encode_sample`.
- **`--store-dir`** still behaves as before.

## Reviewer's commands, run in its own temporary copy

- `make`, `make test` and `make asan` all exited 0.
- `valgrind --leak-check=full --error-exitcode=1 --track-fds=yes ./build/test_capture_socket` exited 0.
- Two mutants, described in S2 above.
- A throwaway measurement of `AF_UNIX` send capacity, described in S1 above.
- `plant-capture` usage-error runs only.

No `/dev/i2c-*` device was opened, no sensor or hub process was used, and nothing here is a live or soak result.
