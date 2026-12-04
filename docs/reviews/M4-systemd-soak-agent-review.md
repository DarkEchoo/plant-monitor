# M4: systemd unit ready for the 48-hour soak: fresh-context agent review

Date: 2026-12-04. Branch `michael/systemd-soak`, from main at 673399c
(PR #34 merged). Reviewer: a fresh-context Claude agent, read-only, given
CLAUDE.md, the uncommitted diff against `origin/main`, and the goal of the
change. It was asked to check every claim against the code, not the docs.
This review does not replace Jesse's review of the PR.

## Scope

- `deploy/systemd/plant-monitor@.service`: the children become
  `hub:last:hb=hub`, `light:hb=light` and `soil:hb=soil` (the hub no
  longer has `:once`); paths and start order are unchanged.
- `deploy/systemd/README.md`: status, folders, soak risks, Pi tests
  reworded for the final setup, and new sections "Keeping old evidence
  before a fresh run" and "48-hour soak".
- Stale comments: `include/ipc/heartbeat.h`,
  `include/supervisor/supervisor.h`, `include/supervisor/supervisor_linux.h`,
  `docs/design.md`.
- `src/supervisor/supervisor.c` `--help`: the advice to run the hub as
  `hub:last:once` is replaced by the deployed example; the matching
  assertions in `tests/test_supervisor.c` are updated.

## What the reviewer verified as correct

- The parser accepts the three child specs; the longest child uses 8 of
  its 30 arguments, and `--heartbeat-fd 3` is appended after them.
  `plant-hub` and `plant-capture` both accept `--heartbeat-fd`.
- `run/` (supervisor files and `NAME.log`) and `data/` (storage logs,
  `hub.lock`, `hub.sock`) share no names.
- The soak recorder classifies processes by program name and the word
  after `--sensor`, so the appended `--heartbeat-fd 3` does not change it.
  Every recorder option in the README exists; `--hub-log` is the hub's
  text log (`run/hub.log`).
- The evidence commands: the folders are owned by the service user, so
  the checksum steps need no sudo; the manifest's relative paths check
  from the moved folder; `mv` within `/var/lib` is a rename. Recovery can
  `ftruncate` a torn tail (`src/storage/recovery.c`), so the warning never
  to run a hub on old evidence is needed.
- Timing and policy claims match the code: 60 s first heartbeat, 30 s
  gap, SIGKILL 10 s (`:last`) or 15 s after a hang, backoff 1 s doubling
  to 60 s, `child_degraded` after 3 failures, DEGRADED not restarted, a
  refused log exits 1 and is retried.
- The `--help` text is 2301 bytes, within the test's 4096-byte buffer.
  The test is not weakened: the two removed assertions checked wording
  that no longer exists; the new ones check all three example lines, the
  `NAME:once` line, and that `hub:last:once` is absent.
- No other stale `:once` or "hub does not send heartbeats" text outside
  `docs/reviews/`, `transcripts/` and `promptlogs/`.

## Findings and how each was handled

No bugs. All findings were nits.

| # | Severity | Finding | Handling |
| - | -------- | ------- | -------- |
| 1 | stale doc | design.md failure table, slow-disk row: "restart (once `:once` is dropped)". | Fixed: the unit runs the hub without `:once`. |
| 2 | stale comment | `tests/test_supervisor_linux.c` `test_once`: ":once is how plant-hub runs until its restart is checked on the Pi". | Fixed (comment only; the test is unchanged). |
| 3 | unsupported claim | README and unit said `systemd-analyze verify` was run on the Pi, citing a PR that did not exist yet. | Fixed: the output is recorded in `M4-systemd-soak-pi-results.md`, which both now cite. |
| 4 | stale doc | design.md failure table: "missed heartbeats, once the supervisor exists". | Fixed: "no heartbeat for 30 s (plant-supervisor, `:hb=hub`)". |
| 5 | unsafe step | `STAMP` lives in one shell; in a new SSH session it is empty, so `mv` would target `plant-monitor.before-`. | Fixed: `STAMP` is printed and written down, and the `mv` runs only if `STAMP` is set and the target does not exist. |
| 6 | soak risk | Heavy checks during the soak add CPU and SD-card load that could look like a hub hang. | Fixed: the README says to avoid them during the soak, or record when they ran. |
| 7 | soak risk | The unit stays enabled, so a reboot between moving evidence and the soak start recreates the folders and starts early. | Fixed: evidence step 1 uses `systemctl disable --now`; soak step 4 uses `enable --now`. |

## Found by the author, not the reviewer

`systemd-analyze verify` cannot check the programs the unit runs, because
`ExecStart=` runs `/bin/sh`. On the Pi, `~/plant-monitor` was a build from
Oct 28 with `plant-capture` but no `plant-supervisor` or `plant-hub` (it
was not changed). "Before installing" now says to build the merged
`main` there and check that the four programs exist.
