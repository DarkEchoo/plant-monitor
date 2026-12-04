# M4: hub heartbeats (--heartbeat-fd): fresh-context agent review

Date: 2026-12-03. Branch `michael/hub-heartbeat`, from main at 0b4198c
(PR #33 merged). Reviewer: a fresh-context Claude agent, read-only, given
CLAUDE.md, the uncommitted diff, the approved plan, and pointers to the
capture sender (`src/capture_hb_pipe.c`), the supervisor reader
(`src/supervisor/supervisor_linux.c`) and the hub core (`src/hub/hub.c`).
This review does not replace Jesse's review of the PR.

## Scope

`plant-hub --heartbeat-fd N`: contract v1 messages (process 3, state OK)
sent right after each text log `heartbeat` line, using Jesse's
`heartbeat_encode` unchanged; an unusable descriptor exits 2; the
slow-disk risk is documented in docs/design.md ("Hub heartbeats and a
slow disk").

## What the reviewer verified as correct

- `next_heartbeat_ns` changes only in `hub_timers`, right after the
  heartbeat line, so `run_timers` sends exactly when a line was logged;
  a failed text log write is fatal, so no message goes out without a line.
- Clock failures: no line and no message; `mono_ns` is never 0 when sent.
- The first message after `hub_open` matches its final `hub_timers` call.
- Exit codes (2 unusable fd before the lock or folder is touched, 1 for a
  failed system call, EPIPE or a short write), SIGPIPE ignored before the
  first write, errno saved, `hub_main` passes the status through.
- `parse_fd` overflow and repeated-option handling.
- design.md timing claims against the supervisor code (30 s hang, 20-30 s
  stall window, SIGKILL 10 s later for a `:last` child, 60 s first
  deadline, 32-record batch, 59 s flush age).
- No CLAUDE.md violations found.

## Findings and how each was handled

| # | Severity | Finding | Handling |
| - | -------- | ------- | -------- |
| 1 | test weakness | No test proved the hub sets `O_NONBLOCK` on a blocking pipe; removing that code would still pass. | Fixed: `test_heartbeat_pipe` keeps the write end open until `heartbeat_fd` is logged and asserts `O_NONBLOCK` on the shared open file description. |
| 2 | doc inaccuracy | design.md said a stall ending within 10 s gives a planned shutdown "at the next wait"; the SIGKILL is not cancelled by a late heartbeat, so the shutdown (drain, final write and fdatasync) must also finish before it, and the stop is seen at the next loop pass. | Fixed: wording corrected. |
| 3 | test weakness | Pairing was checked by count only, not that a message carries its line's `mono_ns`; `text_has(" fd=")` was nearly vacuous. | Fixed: the first two messages' `mono_ns` must appear as `event=heartbeat mono_ns=<n>`; the `heartbeat_fd` line is matched with its fd. |
| 4 | nit | The first send uses `now_errno == 0` as a stand-in for "hub_open logged a heartbeat line". | Comment added at the call explaining the dependency on `hub_timers` being `hub_open`'s last call. |
| 5 | nit | `deploy/systemd/plant-monitor@.service` still says the hub does not send heartbeats. | Not changed: Jesse's file. Noted in the PR as a follow-up (add `:hb=hub`, drop `:once`). |
| 6 | nit | The exit-1 `heartbeat_fd_error` path (fcntl/fstat failing on a valid fd) and resuming after a full pipe are untested. | Accepted: no syscall seam in hub_linux.c for the first; the second is the same write path as the tested ones. |

## Found by the Pi checks after the review

The first full run (`make memcheck`, folder
`~/plant-monitor-check.hubhb-final-ki1tj9`) failed at
`test_hub_linux.c:1154: test_heartbeat_pipe: Assertion 'second_ns >=
first_ns + 10 * SEC' failed`. Valgrind reported 0 errors. The assertion
was wrong, not the hub: `hub_open` anchors the heartbeat schedule at the
clock read before recovery and the START sync, while the first line and
message are stamped after them. So the second heartbeat comes 10 s after
that anchor, which is less than 10 s after the first message when the
START sync is slow (here, under Valgrind). Gaps can only shrink, never
grow, so the supervisor's 30 s deadline is unaffected. The test now
checks the actual schedule: the second message must come at least 10 s
after the `hub_start` line (logged before the anchor read), after the
first message, and within 15 s of it. All four checks were then rerun in
a new folder (see the PR's Pi results).

Stale "the hub does not send heartbeats yet" comments also remain in
Jesse's `include/ipc/heartbeat.h`, `include/supervisor/supervisor_linux.h`
and `include/supervisor/supervisor.h`; they are left for Jesse.
