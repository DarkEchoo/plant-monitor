# M5 read-only Cockpit page: fresh-context agent review

**Change reviewed:** an optional, read-only Cockpit monitoring page for the
plant monitor, on branch `cockpit-dashboard` (based on `2ac298a`).
- New: `interface/exporter/plant_monitor_view.py`,
  `interface/cockpit/plant-monitor/` (page), `deploy/cockpit/` (exporter
  unit, listen example, README) and `tests/interface/`.
- Changed: `Makefile` (new `interface-test` target, separate from
  `make test`), `docs/design.md` (one bullet recording the, at the time, Tailscale-only
  access exception) and `.gitignore` (`__pycache__/`).
- Not changed: product code, `deploy/systemd/plant-monitor@.service`, the
  Pi, `v0.1.0`, and the soak evidence.

**Reviewer:** one fresh-context Claude Code subagent with no session history.
- **Instructions:** read-only review; no file edits, state-changing git commands, network, SSH or sudo. It reviewed the uncommitted tree **before** the fixes below.
- **When and where:** 2026-12-06, Jesse's WSL desktop (x86-64, systemd 259).

**This review does not replace Michael's review.**

## Reviewer's test results (before fixes)

- `make interface-test NODE=node.exe`: lint OK, Python 16/16, Node 12/12.
- `bash tests/interface/sandbox_check.sh` (user mode): 14/14 probe checks as expected, 2 settings refused by the user manager (`RestrictAddressFamilies=none`, `CapabilityBoundingSet=`).
- `make test`: exit 0.
- It also confirmed that:
  - all 12 fixture lines match the soak note at `6ab52c0` (PR #39) verbatim;
  - the product locks with `flock`, so filtering `flock` is the right block;
  - the exporter's field names match the product's log code;
  - the page renders log text with `textContent` only;
  - the systemd object-path escaping is correct;
  - no IP addresses, emails or credentials appear in the change.

## Findings and what was done

| # | Finding | Severity | Outcome |
|---|---------|----------|---------|
| 1 | Reading ages were measured against the last snapshot's clock, so a dead exporter left readings CURRENT forever. | blocker | **Fixed.** `displayedFreshness()` shows no reading as CURRENT unless the snapshot is current and was read without error; a banner says the exporter is not updating. Node test added. |
| 2 | README listen step: if `tailscale ip -4` printed nothing, the drop-in became `ListenStream=:9090` (every interface). | blocker | **Fixed.** The step checks for a `100.*` address and the written line, inside a subshell. |
| 3 | `RemoveIPC=yes` acts on all IPC objects of the product's user when the exporter stops. | should-fix | **Fixed.** Removed. |
| 4 | The 512 KiB snapshot cap was not enforced (report text, storage tails and file count were unbounded). | should-fix | **Fixed.** At most 8 storage files are dumped, then trimming runs in steps down to a last resort. Test with oversized reports, logs and tails. |
| 5 | The `storage-dump` deadline was checked only per output line, so a silent hang blocked the exporter, and SIGTERM waited for the dump. | should-fix | **Fixed.** `select()` with 30 s per file and 60 s per run; a stop request is checked every 1 s. Tests for a silent hang and for a stop request. |
| 6 | The page detected new snapshots with the `tag` argument of `.then`, which may not be passed. | should-fix | **Fixed.** It compares `content.seq`. |
| 7 | A replaced log's timeline events were not cleared (duplicates). | should-fix | **Fixed** in `reset_state`; test added. Sorting across boots is documented as a known gap. |
| 8 | README step 7 symlinked the page from the product user's home (needs a permission change; the page stays writable by that user). | should-fix | **Fixed.** Root-owned copy to `/usr/local/share/cockpit/plant-monitor`. |
| 9 | `sandbox_check.sh` did not prove that `storage-dump` ran inside the sandbox. | should-fix | **Fixed.** It asserts `NO_RECORDS` and exit 1 on the empty stand-in file; the README explains which `flock` probe shows the filter. |
| 10 | Error paths (`/proc` reads, log opens, data folder listing) were not logged; `os.write` was not looped. | should-fix | **Fixed.** `note_error()` logs each error when it starts, changes or clears; the write loops. Tests added. |
| 11 | `__pycache__` was not ignored. | should-fix | **Fixed** in `.gitignore`. |
| 12 | The first heartbeat could miss 60 s on the Pi under `CPUQuota=5%`. | should-fix | **Partly fixed.** The heartbeat is now logged before the first tick's work, and the first dump waits for the second tick. **Pi timing not measured yet.** |
| — | Nits: wrong comment names, probe functions without docstrings, banner said STALE where a reboot gives UNKNOWN, an absurd `wall_ns` could break rendering, a negative line count was accepted, stat races in the soak reader. | nit | **Fixed.** |
| — | Nits: a killed supervisor leaves children shown with their last state; `status_line` is not reset on `supervisor_start`; a capped partial line can be parsed as a fragment. | nit | **Not fixed.** The first is documented as a known gap. |
| — | Python under `tests/interface/` | nit | **Kept.** These are interface tests; no OS mechanism is in Python. |

## After the fixes (WSL)

- `make interface-test NODE=node.exe`: `lint_readonly: OK`, Python 23/23, Node 14/14.
- `bash tests/interface/sandbox_check.sh`: OK. All 14 probe checks came out as expected, `storage-dump` ran in the sandbox, and the same 2 settings were refused by the user manager.
- `systemd-analyze verify` on the unit: exit 0.
- `make` and `make test`: exit 0. No C code changed, so `make asan` and `make memcheck` do not apply.
- **Real data:** the exporter (`--once`) ran on read-only copies of the M4 soak logs, verified against the #39 manifest with `sha256sum -c`. `storage-dump` gave 21,127 records (18,108 light, 3,018 soil, `bad=0`) and the snapshot was 190,647 bytes.

## Not verified (pending on the Pi)

- `MODE=system` sandbox check under systemd 257, including `PrivatePIDs`, `RestrictAddressFamilies=none` and the empty `CapabilityBoundingSet=`.
- Page rendering in Cockpit, module loading under Cockpit's CSP, and D-Bus `Properties.GetAll` from a non-admin viewer.
- First-heartbeat time, catch-up time and memory under the unit's limits.
- Tailscale grant, listener addresses, and that the soak manifest still verifies after installation.

## Round 2: Michael's review of `208d518` (2026-12-07)

**Michael's own checks (on the Pi, Python 3.13.5, systemd 257, in a temporary folder):**
- He ran: `lint_readonly.sh` OK, and the Python exporter tests, 23/23 OK.
- He did not run: the Node page tests (Node is not installed on the Pi or his Mac), `sandbox_check.sh`, or the browser checks.

| # | Michael's finding | Outcome |
|---|---|---|
| 1 | The Tailscale exception: he will confirm separately what he agreed to. Should it go in `CLAUDE.md`, and should the instructor see it? | **His decision, open.** The README and `design.md` now say his written confirmation is pending on #41. `CLAUDE.md` is not edited. |
| 2 | A freshly opened page treated the first snapshot it read as current for up to 15 s, so a hung exporter's last readings showed CURRENT. | **Fixed.** `observeSeq()` sets the change time only when `seq` changes **after** the first read. `snapshotFreshness()` is UNKNOWN until then, and STALE if 15 s pass with no change; a "checking" banner shows meanwhile. Two Node tests added. A mutant that trusts the first read fails the new test. |
| 3 | `storage-dump` ran inside the tick, before the snapshot write (up to 60 s), so the page would call the exporter stale every 5 min. | **Fixed.** `DumpWorker` runs the dump in a background thread. Snapshots carry the last completed result plus `running`/`started_mono_ns`, and the page says "running; the table shows the previous run". Test: with a fake dump that takes 4 s and a 1 s tick, at least 3 snapshots are written while it runs. A synchronous mutant fails this test. A test also checks that a crash inside the thread becomes an error result. |
| 4 | Abandoned dumps are never killed and count against `TasksMax=8`. | **Fixed and documented.** Abandoned processes are tracked and reaped with `poll()`. While one is alive no new dump starts (the error is shown), so at most one is ever left over. Test: timeout, then refused, then reaped and run. Added to the README's known gaps. |
| 5 | The unit uses `~/plant-monitor/build/storage-dump` (dated Oct 28), but the sandbox check used a fresh build. | **Fixed.** `STORAGE_DUMP=` selects the binary; the check prints its SHA-256, size and date. README step 1 now uses the unit's binary. **Evidence:** `git diff d1b787c v0.1.0` over `storage_dump_main.c`, `record.c`, `crc32.c`, `record.h` and `crc32.h` is empty, so `storage-dump`'s sources did not change after Oct 28 (`d1b787c`). This does not prove the binary itself was built from them: that is the Pi check. |
| 6 | Silent error paths in `soak_results` (`glob`, `mtime_or_none`, the `.stderr` stat). | **Fixed.** `os.scandir` with a logged error. Stat errors are logged except ENOENT (the file vanished, or there is no `.stderr` file, which shows as "?"). Test added. |

**Mistake caught by the tests:** the first run of the new tests failed in two older tests. A hung test dump left over from one test, correctly, blocked the next test's dump. Each test now starts with an empty abandoned list. This is test isolation, not a weaker check: the hang test now also asserts that its dump was recorded as abandoned.

**After the round-2 fixes (WSL):**
- `make interface-test NODE=node.exe`: `lint_readonly: OK`, Python 27/27, Node 16/16.
- `bash tests/interface/sandbox_check.sh`: OK. The exporter's thread runs inside the sandbox, and the same 2 settings were refused by the user manager.
- `systemd-analyze verify` on the unit: exit 0.
- `make` and `make test`: exit 0.
- **Real data:** the exporter (`--once`) on the verified soak copies still reports 21,127 records (18,108 light, 3,018 soil, `bad=0`).

**Still pending:** Michael's confirmation (item 1), and the Pi checks (`MODE=system` with `STORAGE_DUMP` set to the unit's binary, the browser, and timing, including dump duration and `seq` advancing during a dump).

## Round 3: Pi sandbox check, `RestrictAddressFamilies=none` refused (2026-12-07)

**What happened on the Pi** (Debian 13, systemd 257, `MODE=system`, from a separate checkout of `e3ee037`, against the unit's own `storage-dump`; Jesse ran it):
- Setup checks passed: `~/plant-monitor` at `v0.1.0` with no local changes; the product unit disabled and inactive; the service's `storage-dump` (SHA-256 `87f9bf44…03f3`) byte-identical to a fresh build from the same sources.
- The manager **refused `RestrictAddressFamilies=none`**; every other probe passed, as Jesse reported.
- **The old script still printed OK**, because it only listed refused settings. That was a test weakness: a refused sandbox setting must fail the check.

**Cause, as established locally (WSL, systemd 259):**
- `systemd-run -p RestrictAddressFamilies=none` fails with "Failed to set unit properties: Invalid argument": the transient-property path does not accept `none`.
- `systemd.exec(5)` documents `none` for unit files. A runtime unit file with that line verifies, loads, and makes `socket()` fail with EAFNOSUPPORT (97) for AF_UNIX, AF_INET, AF_INET6 and AF_NETLINK.
- `systemctl show` prints `RestrictAddressFamilies=` (empty) for `none`, the same as no restriction, so only behaviour proves it.
- An allow-list `AF_UNIX` followed by `~AF_UNIX` also works transiently. It was **not** used, because `systemd.exec(5)` does not document how those two assignments combine.

**Which restriction blocked socket creation in the Pi run:** not `RestrictAddressFamilies=`, because it was never applied. The socket probes were blocked by `SystemCallFilter=~@network-io` (`socket`, `connect` and `socketpair` are in that group), returning the unit's `SystemCallErrorNumber=EPERM` (errno 1). This conclusion rests on the setting being refused and on the local reproduction (errno 1 with the full sandbox); the errno values in Jesse's saved output from that first Pi run were not reviewed.

**Fix (test only; the unit file is unchanged and keeps the documented `RestrictAddressFamilies=none`):**
- `sandbox_check.sh` now applies the sandbox from temporary unit files generated from the deployed unit, in `$XDG_RUNTIME_DIR/systemd/user` (user mode) or `/run/systemd/system` (system mode).
- `systemd-analyze verify` runs on each unit; any message naming it fails the check. The units are loaded with one `daemon-reload`, run once, then stopped and removed.
- A layer unit with only `RestrictAddressFamilies=` (plus `SystemCallArchitectures=native`) must give EAFNOSUPPORT for all four families. It also reports `socketpair()` (allowed there, as documented).
- The probe gains `deny:socketpair` (15 checks).
- In `MODE=user`, the two empty capability settings are listed as not tested. A user manager cannot apply them: such a user unit verifies, then fails to start with status 218 (CAPABILITIES). `MODE=system` skips nothing.

**Fresh-context agent review of the fix:** no blockers. Should-fix items, all fixed:
- an interrupted start left a unit running: cleanup now stops units first and traps INT/TERM/HUP;
- `verify` could fail on unrelated units on the Pi: only messages naming the test unit count, and the others are printed;
- the unsafe-path check missed `$`, `&`, `#` and `;`, and did not cover `STORAGE_DUMP`: one `safe_path()` now covers `HOME`, `STORAGE_DUMP` and the checkout.

A second review pass confirmed all eight items and found four more nits, also fixed: a second Ctrl-C could cut cleanup short (signals are now ignored during cleanup); an unloaded unit is now caught (`LoadState`); and two README sentences. Nits from the first pass, also fixed: stale result values, verify before install, one reload, the README's "which layer answers" text (observed, not guaranteed), the socketpair evidence, and removing only the folders the run created.

**After the fix (WSL, user mode):**
- `sandbox_check.sh` OK:
  - 34 settings applied, 2 listed as not tested;
  - the af layer 4/4 errno 97, and `socketpair` allowed there;
  - the exporter and probe both `Result=success`;
  - 13 deny checks BLOCKED (`socket`, `connect` and `socketpair` with errno 1) and 2 need checks ALLOWED.
- **Interrupt test:** runs interrupted with SIGINT at 0.3, 0.6, 1.0, 1.5 and 2 s left 0 unit files, 0 loaded units and 0 temporary folders.
- **Path guard:** it accepts a normal path and rejects paths containing space, `$`, `&`, `#`, `%`, `'` and `;`.
- `make interface-test`: lint OK, Python 27/27, Node 16/16. `systemd-analyze verify` on the deployed unit: exit 0. `make test`: exit 0.

**Pi rerun:** done at `6cef52f`; see round 4.

## Round 4: Pi rerun at `6cef52f` and preservation check (2026-12-07)

**Source of these results:** Jesse ran both checks on the Pi (Debian 13, systemd 257) and reported the outcomes below. The raw logs stay on the Pi (`~/pm-pr41-sandbox-6cef52f-*.txt`, `~/pm-pr41-step4-*.txt`, `~/pm-pr41-rununits-*.txt`); the agent did not see them. What each "passed" means is defined by the checks listed here, not by inspection of the logs.

**Sandbox check:** `STORAGE_DUMP=/home/plantmonitor/plant-monitor/build/storage-dump MODE=system bash tests/interface/sandbox_check.sh`, from a separate checkout at `6cef52ffe27abd5db7af63e022f1fe3934b0bec0`. Jesse reported that it passed. The preservation script (below) also re-checked the saved output and found:
- exactly one `== mode=system, systemd …` line and the service binary's SHA-256 `87f9bf44…03f3`;
- no `NOT TESTED` and no `FAIL` line, so every unit setting was applied, including `PrivatePIDs=`, the empty `CapabilityBoundingSet=` and `RestrictAddressFamilies=none`;
- 4 `deny:af_* BLOCKED errno=97` lines (the address-family layer on its own);
- 3 units with `Result=success ExecMainStatus=0` (af, exporter, probe);
- 13 `deny:` lines BLOCKED, none ALLOWED, and 2 `need:` lines ALLOWED;
- the last line `sandbox_check: OK (mode=system; every unit setting applied)`.

**Preservation check** (a read-only script kept outside Git; it compares against the baseline taken before the Pi checks and never rewrites it). Jesse reported `RESULT: 0 failed check(s)` and exit 0. Its checks:
- `~/plant-monitor` at `v0.1.0` with no local changes;
- `plant-monitor@plantmonitor.service` disabled and inactive, no `plant-` processes;
- `storage-dump` SHA-256 unchanged;
- mode, owner, group, size and mtime of every file under `/var/lib/plant-monitor` and the soak folders identical to the baseline;
- every entry of `manifest-soak-20261204-173359.sha256` (from `6ab52c0`) re-hashed with `noatime` reads and matching;
- no `pm-sandbox-check` unit files or loaded units, and no temporary folders;
- the checkout used was `6cef52f`.

**Correction (`run-*` units):** the script also printed, for information, a count of 5 loaded units matching `run-*`, which the agent had labelled "transient run-* units". That label was wrong: the pattern matches every unit type. Jesse's read-only inspection showed all 5 are mount units for folders under `/run`, with no `run-*` services (the kind `systemd-run` creates) and no sandbox units. They are not test leftovers, and nothing was stopped or removed. The script's label was corrected.

**Code tested:** the PR's code at `6cef52f`. The commit adding this round changes only this record and the PROMPTLOG, so no test was rerun for it.

**Now verified** from the round 1 "not verified" list: the `MODE=system` check under systemd 257, including `PrivatePIDs=`, `RestrictAddressFamilies=none` and the empty `CapabilityBoundingSet=`.

**Still not verified (after Michael's approval and the merge):** the page in Cockpit (CSP, module loading, D-Bus `Properties.GetAll` as a non-admin viewer); first-heartbeat, catch-up and dump timing, and memory under the unit's limits; the Tailscale grant and listener addresses; and that the soak manifest still verifies after installation. Michael's confirmation of the Tailscale-only exception is also still open.

## Round 5: Michael's re-review of `6b77224` (2026-12-08 UTC)

**His verdict:** changes requested for one bug. All six points of his first review are addressed. He did not run the Node page tests (Node isn't installed on his machines), the browser checks or the timing checks. He requires those checks, and the fix, before merging.

| # | Michael's point | What changed | Evidence |
|---|---|---|---|
| 1 | `DumpWorker.view()` returned a shallow copy, so trimming an oversize snapshot (`trim_everything` empties `records_tail`) changed the worker's stored result, for up to 5 minutes. | `view()` returns a deep copy (at most 8 files × 20 records). | New test: trim one snapshot, then the next `view()` still has the records. It **fails on `6b77224`** (`[] != [...]`) and passes now. |
| 2 | `note_error` is called from two threads, and its check-then-set is unlocked. | A small lock (`_ERRORS_LOCK`) covers only the check and the update. Logging happens after it is released. | Race test: a stand-in dict lines up two threads after their read. It **fails on `6b77224`** (2 log lines, expected 1). Another test confirms the lock is not held while logging. |
| 3 | Tailscale exception decided: only for optional remote access to the read-only dashboard; the product stays fully offline; a team decision, not instructor approval. He is fine with it going into `CLAUDE.md`. | Recorded in those terms in `deploy/cockpit/README.md`, `docs/design.md` and `CLAUDE.md` (one bullet under Hard constraints). The "pending" wording is removed. | Text review. |
| — | Browser and timing checks before merge. | The README's install section is now "Pre-merge validation on the Pi (isolated PR deployment)", replacing the earlier after-merge plan. New read-only tool `tools/pi_timing_check.py`. | See below. Nothing has been run on the Pi yet. |

**The isolated PR deployment:**
- the PR runs from its own checkout at the commit under test;
- the exporter unit is installed in `/run/systemd/system` only, started but not enabled;
- the listen drop-in is persistent, so a reboot cannot widen the listener;
- access times are recorded before and compared first afterwards;
- a roll-back section is included.

The product checkout, the product unit, its permissions and the soak evidence are not touched.

**`tools/pi_timing_check.py`** (Python, in `tools/` per `CLAUDE.md`). It starts, stops and writes nothing. It runs as the product user, with only `sudo -n journalctl` for the journal. It measures:
- start line to first heartbeat (under 60 s);
- catch-up, which counts only once every log is present and read to its end;
- each `storage-dump` run, which must exit 0 on every file with no error;
- the longest gap between snapshot `seq` changes (under the page's 15 s, including during dumps);
- peak memory, from `MemoryPeak` or the cgroup's `memory.peak`;
- that the unit is the same invocation with no restarts;
- that the product unit's state is unchanged.

Its exit status counts every FAIL **and** every NOT MEASURED.

**Fresh-context agent review of this round:** no blockers. It confirmed both code fixes, including that the race test is deterministic and fails on the old code.

Should-fix items, all fixed:
- the atime comparison ran after the checksum reads that could change atimes; it now runs first, with a `relatime` caveat;
- no README step put the checkout on the commit under test; step 0 now does;
- NOT MEASURED did not count against the result;
- a broken `storage-dump` only printed `info` lines;
- catch-up passed trivially with missing logs;
- a manual restart went unnoticed.

Nits acted on: the tool runs as the product user instead of root, and it moved from `tests/interface/` to `tools/`. The "2026-12-08 UTC" date is GitHub's timestamp of Michael's re-review (`2026-12-08T02:37:24Z`).

**Results (WSL desktop, not the Pi):**
- `make interface-test`: lint OK, Python 33/33, Node 16/16.
- `sandbox_check.sh` (user mode): OK.
- `systemd-analyze verify`: exit 0, and the unit file is unchanged since `6cef52f`.
- `make` and `make test`: exit 0.
- **Timing tool against the exporter**, run as a temporary user unit on the manifest-verified soak copies with `CPUQuota=5%`, `MemoryMax=64M` and the real `storage-dump`: `RESULT: 0 failed, 0 not measured`.
  - first heartbeat 0.000 s after start;
  - catch-up 56.1 s;
  - longest `seq` gap 5.0 s, with snapshots advancing during dumps;
  - `storage-dump` 21,127 records, exit 0, about 1.4 s;
  - peak memory 12.9 MiB.
- **Negative cases**, each reported as FAIL:
  - a paused exporter (19–24 s `seq` gaps);
  - a `storage-dump` stand-in that exits 3;
  - a manual restart (different invocation).
- The soak copy was unchanged, and no test units were left.

**Pending (blocks the merge):**
- on the Pi, at the new commit: the sandbox check (the exporter changed), the isolated deployment, the timing check, the browser check and the preservation check;
- Michael's re-review.

None of these has been performed.

## Round 6: failed Pi timing run at `416f1b6`, and the fix (2026-12-08)

**The Pi run, as Jesse reported it.** It was run from the isolated PR deployment (runtime exporter unit, product `disabled inactive`), and the agent has only his summaries; the raw logs stay on the Pi, so no measured values are recorded here.
- `tools/pi_timing_check.py` **failed**: snapshot stalls past the page's 15 s staleness limit, and a `storage-dump` timeout.
- Read-only diagnostics, taken before stopping the exporter, showed heavy CPU-quota throttling.
- The kernel boots with `cgroup_disable=memory`. So **`MemoryMax=64M` is not enforced on this Pi** and memory was **not measured**.
- Only the exporter was then stopped, and the preservation check passed.
- Recorded on #41 (comment 7505626812).

**Investigation (desktop; Pi evidence pending the retest):**
- **Cost profile:** parsing all 27.7 MiB of soak logs costs about 0.6 s of CPU (0.021 s per MiB), and a steady-state tick about 0.5 ms (building the 190 KiB snapshot included). The worst catch-up tick took 91 ms of CPU: up to 1 MiB from each of 4 logs, bounded by bytes, not time.
- **Why that hurts:** under `CPUQuota=5%`, each CPU millisecond costs about 20 ms of wall time, and the Pi 3 runs Python several times slower. One catch-up tick can therefore outlast 15 s. A dump started during catch-up also shares the quota, and misses its 30 s deadline.
- **Emulation of a slower CPU** (`CPUQuota=0.5%`, 1 s period), old exporter (`416f1b6`) vs fixed:

| | old `416f1b6` | fixed |
|---|---|---|
| longest gap between snapshot `seq` changes | **30.0 s (FAIL)** | 6.0 s |
| `storage-dump` errors in any snapshot | **timeout in the first dump** | none |
| catch-up | 152 s | 139–177 s |
| throttled periods | 192 / 227 | 153 / 221 |

**Fix (exporter; the page and unit file are unchanged, so the copies already installed on the Pi stay valid):**
- **Catch-up bounded by time:** each tick reads logs for at most 2 s of wall time (`TICK_WORK_BUDGET_S`), after at least one 64 KiB chunk per log. The starting log rotates each tick.
- **No dump during catch-up:** no `storage-dump` starts while a log is catching up (`--once` excepted), shown in the snapshot as `storage.deferred_for_catch_up`. A missing or unreadable log does not count as catching up.
- **Usage logging:** heartbeats, and a `dump_done` line after every dump, carry `getrusage` CPU time and peak RSS for the exporter and its largest finished dump.
- **Atomic log lines:** `log_event` writes each line in one write, under a lock, because it now runs from two threads.

**Timing check (`tools/pi_timing_check.py`):**
- **A false PASS fixed:** it judged `storage-dump` only by the last snapshot, so the desktop 1% emulation passed despite a timeout in its first dump. It now fails on a dump error in **any** snapshot.
- **Catch-up:** it now requires every log to be present, without an error, and read to its end.
- **Memory without the memory controller:** it measures the main process's `VmHWM` from `/proc` plus the largest dump's peak from the journal, compares the sum with the 64 MiB budget, and states whether the budget is enforced. If no dump has finished, memory is NOT MEASURED.

**Memory, honestly:**
- On this Pi, memory is measured, not contained.
- The dump figure is an upper bound: Linux records the forked exporter before `exec`.
- **Proposed, not applied:** a `LimitDATA=` per-process limit (`RLIMIT_DATA`, kernel-enforced without cgroups), set from the Pi's measured `VmData` with a margin. `LimitAS=` is unsuitable: on the desktop, the virtual size was about 160 MiB against about 20 MiB resident.
- No kernel change and no reboot.

**Fresh-context review:**
- **Pass 1:** one blocker and three should-fix items, all fixed.
  - **The blocker:** a log that went missing mid-catch-up stayed "catching up" and would have blocked every dump.
  - **A false PASS on memory:** a dump finishing after the last heartbeat counted as 0 MiB. Fixed with the `dump_done` line.
  - **Deferral not visible:** there was no flag in the snapshot.
  - **Overclaiming:** the README now says the Pi steady-state dump is unproven.
- **Pass 2** confirmed the fixes and found two problems they introduced, both fixed:
  - log lines from two threads could merge;
  - a read error could count as caught up.
- **Left as a known gap:** the page doesn't yet show the deferral flag, so that the installed page stays identical for the retest.

**Results (desktop, not the Pi):**
- `make interface-test`: lint OK, Python 44/44, Node 16/16.
- **Mutation runner** (fresh scratch copies, unittest exit status): the unmodified copy passed. Removing the time bound, the dump deferral, or the missing-log fix was each caught by the expected test(s), and the working tree was unchanged.
- `sandbox_check.sh` (user mode) OK.
- The unit file and page are unchanged since `416f1b6`.
- `make test` exits 0.
- **Final emulation (0.5%):** `0 failed, 0 not measured`. Longest gap 6.0 s, no dump error, catch-up 177 s, memory 39.1 MiB as an upper bound.

**Pending (blocks the merge):** the Pi retest of the fixed commit:
- `MODE=system` sandbox check;
- the 900 s timing check, which must end `0 failed, 0 not measured`;
- the browser check;
- the preservation check;
- Michael's review.

## Round 7: Pi retest of `d374039` and local-network access (2026-12-08)

All Pi results here are **as Jesse reported them**. The agent saw no raw logs, so the measured values (gap, catch-up, memory, dump) are not recorded yet, and none are estimated.

- **Retest of `d374039`: passed.** That covers the `pm-pr41-retest.sh` phases: checkout move with page and unit unchanged, `MODE=system` sandbox check, SSH inspection, installed page and unit verified, 900 s timing check, and the final preservation check. Recorded on #41 (comment 7506420032).
- **Memory:** measured, **not cgroup-enforced**. The kernel boots with `cgroup_disable=memory`, so `MemoryMax=64M` has no effect on this Pi. `LimitDATA=` is still only a proposal.
- **Exporter:** runtime-only unit in `/run/systemd/system`, not enabled; it is gone after a reboot. It was left running after the retest and has not been restarted since.
- **Local-network access (`482b618`; Jesse chose the whole LAN):** `pm-pr41-lan.sh` passed.
  - **Read-only inspection first:** the LAN address was verified on the default-route interface.
  - **Login block:** `plantmonitor` is added to `/etc/cockpit/disallowed-users`. SSH and the product are untouched.
  - **Listener:** `zz-lan.conf` sorts after `listen.conf`, which stays unchanged.
  - **Checked:** exactly three listeners (loopback, Tailscale, LAN), no wildcard.
  - **Restart:** Cockpit restarts only after a typed confirmation. The exporter is not restarted.
  - **Rollback:** the script prints exact rollback commands.
- **Preservation after the LAN change: passed.**
- **Pending:**
  - the browser checks as the viewer account: Jesse over Tailscale, Michael over the LAN;
  - the measured values from the retest log;
  - Michael's re-review and approval.
- **Remaining access limitations:**
  - **Tailscale:** which tailnet owns the Pi, whose access policy applies, and which devices that policy allows to reach port 9090 are not verified. No rules were changed.
  - **LAN:** any device on the LAN can reach the Cockpit login page. Only the password protects it, and the viewer account is the only one meant to log in. The LAN address should be reserved by DHCP.
  - **SSH:** the viewer account can still log in over SSH, since password authentication is on. The `DenyUsers` restriction is proposed, not applied.
  - **Certificate:** Cockpit's certificate is self-signed, so each browser must compare the SHA-256 fingerprint with the Pi's before accepting it.

## Round 8: readable sensor measurements (2026-12-08)

**Request (Jesse):**
- show light in lux and soil in counts, with only the calibrated interpretation that exists;
- keep the latest valid reading apart from the latest failed attempt;
- never imply that the historical soak data is current;
- reuse the snapshot and the `storage-dump` interface; stay read-only.

Jesse approved the proposal before coding.

**Jesse's browser observation** (reported, not seen by the agent): the storage table shows 21,127 records (18,108 light, 3,018 soil), `bad=0`, exit 0. The other browser checks are still pending.

**Change:**
- **Exporter:** `take_capture` also keeps `last_valid` and `last_failed` per capture run, with `raw_count` added. They reset on `hub_sink_open`. `sample` is unchanged.
- **Page, "Latest readings" card:** two rows per sensor, "latest valid" and "latest failed", each with its own Pi wall time, clock trust, validity, freshness and age.
  - **Light:** lux, plus the stored millilux and raw count. A note explains the datasheet-typical ÷ 1.2 factor (about ±20%, no reference meter).
  - **Soil:** raw counts, plus the hub's own analysis only: state, median of N readings, the measured air (322) and moist (about 850) references, trend and note. A note states that there is no dry point, no threshold and no percentage.
  - **Failed attempts:** shown as a cause ("no value: i2c …, errno …, stage …"); a rejected value is marked "(not used)".
- **Historical data:**
  - a reading from an earlier boot is **STALE**, reason "from an earlier boot", with no age (the monotonic clock can't compare across boots); this was UNKNOWN before;
  - the advice line follows the same rules (60 s hub period) and carries its data label;
  - a banner says none of the readings is current when no row is CURRENT.

**Tests:**
- Python: valid and failed split, raw values kept, reset per run.
- Node: boot relation, earlier boot STALE even with a stopped exporter, raw values, failed text, soil interpretation repeating the hub and ignoring `none`, lux-hours, advice freshness.
- No existing test was weakened. The old boolean `bootOk` assertions still pass.
- The lux-hours test caught a ×1000 unit error in the agent's first version (÷1e6 instead of ÷1000); fixed.

**Performance** (desktop, not the Pi):
- Per-line parsing over all 63,388 real capture lines: 3.90 µs before, 3.91 µs after.
- Single emulation at `CPUQuota=0.5%`: `0 failed, 0 not measured`, longest gap 8.0 s.
- Two concurrent old-vs-new pairs: gaps 8/7 s and 9/8 s; catch-up varied both ways (256/198 s, 297/379 s).
  - In the second pair **both** versions hit the 30 s dump timeout while two copies ran at once. That isn't a regression, but it confirms that the dump is tight under the quota.
  - The agent deleted the first pair's output before reading which checks failed, then reran with the output kept.
- Final snapshot: 196 KB, not trimmed.

**Fresh-context review:**
- Pass 1: no blockers, 3 should-fix items, all fixed:
  - fields the hub writes as `none` displayed as values;
  - advice text could freeze as fresh after the exporter stopped;
  - analysis notes lacked the data label.
- Pass 1 nits, also fixed: the rejected-value wording, row matching by `mono_ns`, and the banner wording.
- Pass 2: all fixes confirmed, with no regressions.

**Results:** `make interface-test`: lint OK, Python 47/47, Node 24/24. `sandbox_check.sh` (user mode) OK. `make test` exits 0. The unit file is unchanged.

**Pending:**
- on the Pi: page reinstall, exporter restart, brief snapshot check and preservation (`pm-pr41-readings.sh`);
- the browser checks;
- Michael's re-review.

## Round 9: brightness bands and "Calibration needed" for soil (2026-12-08)

**Request (Jesse):** readable descriptions beside the values. Jesse approved the proposal before coding.

**Light:**
- **Bands:** a descriptive band per factor of ten (`LIGHT_BANDS` in `parse.js`, documented in the README): very dim < 10 lx ≤ dim < 100 ≤ moderate < 1,000 ≤ bright < 10,000 ≤ very bright.
- **Source:** the reference illuminance table in Wikipedia's "Lux" article.
- **Sensor limit:** at `PLANT_LIGHT_SATURATED_MLX` (54,612.5 lx) the label is "very bright (at the sensor's limit)".
- **Caveat on the page:** the bands describe illumination only, not whether a plant gets enough light, and the ±20% factor makes readings near a band edge ambiguous.
- **Unchanged:** lux, millilux and the raw count stay visible.

**Soil, "relative moisture %":**
- **No suitable calibration exists.** The searches covered `main`, every Michael branch and the 48-hour soak results. The only references (air 322, moist about 850) are documented as not being dry and wet points. On an air-to-moist scale, the soak's own readings would come out at about 103%.
- **What the page shows:** "Calibration needed" by default.
- **Hub field:** a percentage appears only if the hub's analysis writes `soil_relative_moisture_pct` (a whole number from 0 to 100) on its advice line. Any other value shows as unreadable. In both cases the text carries the advice line's own data label and freshness, because the value doesn't come from the row's sample.
- **The page computes nothing.** Any future calculation belongs in Michael's hub analysis (one pipeline).
- **Michael's measurements:** the README lists what he needs: dry and wet references with bursts and reinsertions, a separation check, and records.

**Fresh-context review:**
- Pass 1: no blockers; 2 should-fix items, both fixed.
  - A hub percentage on a LIVE/CURRENT row lacked the advice's own label and freshness.
  - The 0–100 check accepted values like 150.
- Pass 1 nits, also fixed: the soil validity guard, the source of the soak figures, and edge tests.
- Pass 2: all fixes confirmed.
  - **Fixed:** an unreadable hub value now carries the label and freshness bracket too.
  - **Left as a recorded limitation:** the soak figures (806–951, median 866) were computed by the agent from a read-only copy of `soil.log`, which isn't in the repository.

**Results:** `make interface-test`: lint OK, Python 47/47, Node 28/28. `sandbox_check.sh` (user mode) OK. `make test` exits 0. The exporter and unit file are unchanged since `a63255c`, so deploying this is page-only and needs no exporter restart.

**Pending:**
- on the Pi: `pm-pr41-readings.sh` (`a63255c`), then the page-only script, preservation, and the browser checks;
- Michael's re-review;
- the dry and wet soil references (Michael).

## Round 10: Michael's agreements, #42's merge, final consistency pass (2026-12-08)

**Michael's agreements, as relayed by Jesse on 2026-12-08** (not yet written on GitHub; his confirmation on #41 is requested):
- authenticated access over the LAN and Tailscale, while the product stays fully offline-capable;
- no soil moisture percentage until the sensor is calibrated.

The README and `docs/design.md` now record both as relayed. The `soil_relative_moisture_pct` field name and format are still a proposal for him to confirm. `CLAUDE.md` is unchanged: it already permits a LAN-only interface, and its Tailscale exception still applies.

**`main` moved:** #42 was merged at `d6fadee` (merge `d91037f`). #41 and `main` share no changed files. A trial merge (a local commit, not pushed) built, and passed `make test` and `make interface-test` (Python 47/47, Node 28/28).

**Existing evidence for the deployment checks:**
- Jesse's browser observation (soil row: `925 raw_counts · relative moisture %: Calibration needed`) can only appear with the `06c487b` page installed and the `a63255c` exporter running. Older pages have no such text, and an older exporter doesn't write `last_valid`. So both deployments are in place, by inference.
- The logs of `pm-pr41-readings.sh` and `pm-pr41-page.sh`, including their preservation phases, were not pasted. Those results stay unconfirmed.

**Final fresh-context consistency review** (whole PR plus the round 10 edits): 1 blocker, 4 should-fix items and 2 nits, all fixed.
- **Blocker:** the README browser step expected the readings to turn UNKNOWN when the exporter stops. Since round 8, readings that are already STALE (the soak data) stay STALE, and the "exporter is not updating" banner appears. The step now says that.
- **Should-fix:**
  - The README and the page's "not running" banner still said earlier-boot readings show UNKNOWN; they show STALE. The banner is page text, so this needs a page redeploy.
  - Tailscale-only wording was left over: the README decision, the design diagram, and `docs/design.md`.
  - **Uninstall:** removing `listen.conf` with `cockpit.socket` still enabled would fall back to listening on every interface. It now stops the socket first and removes `zz-lan.conf` too.
  - The README still called the Pi dump check "not yet shown"; it now says the retest was reported passed, with values not recorded.
- **Nits:** the viewer account's real name was removed from this record's later rounds; a historical heading in round 1 was clarified.

**Results:** `make interface-test`: lint OK, Python 47/47, Node 28/28.

**Pending:**
- Pi: the page-only redeploy for the banner text (no exporter restart), with preservation;
- the logs of the earlier deployments;
- Jesse's remaining browser items and Michael's LAN browser check;
- the Tailscale policy owner;
- Michael's written confirmation and his re-review.

## Round 10 addendum: Pi page redeploy of `4d1f5e3` (2026-12-08, as Jesse reported it)

The agent did not see the log; these are Jesse's reported results.

- **`pm-pr41-page-4d1f5e3.sh`:** 0 failures, exit 0. The script's exit status covers all of its phases:
  - checkout moved from `06c487b` with the exporter and unit identical;
  - page replaced only after it matched `06c487b`, then verified;
  - exporter not restarted (same invocation, no restarts), and snapshots kept updating;
  - preservation, access times first.
- **Soak checksums:** all 10 soak manifest entries matched.
- **Browser, Jesse over Tailscale as the viewer account:** after a refresh, "the updated page works as expected". Together with his earlier observations (storage table: 21,127 records, `bad=0`, exit 0; soil row: `925 raw_counts · relative moisture %: Calibration needed`), this confirms the page loads and works for the viewer over Tailscale.
- **Still pending, because not specifically confirmed:**
  - the certificate fingerprint comparison;
  - the browser console free of errors;
  - the product unit state shown;
  - the light row (lux and band);
  - the STALE "from an earlier boot" labels and banners;
  - the latest-failed rows;
  - the exporter-stop banner;
  - a refused product-account login.
- **Michael's LAN browser check:** pending; it must come from him.
- **Also still pending:** the logs of `pm-pr41-readings.sh` and `pm-pr41-page.sh` (their deployments are in place by inference), the measured values from the retest log, which tailnet's policy covers the Pi, Michael's written confirmation of his relayed agreements, and his re-review.

## Round 11: Jesse's browser observations over Tailscale (2026-12-08, as he reported them)

Jesse, as the viewer account over Tailscale, page at `4d1f5e3`. No script log was pasted, and no exporter stop was done in this session.

**Observed:**
- **Page:** the Plant Monitor page loads.
- **Product status:** inactive (dead) and disabled; the "plant-monitor is not running" banner appears.
- **Light:** 644.167 lux (644167 millilux, raw 773), band "moderate", valid. This is consistent with the bands: 100 ≤ 644.167 < 1000 lux.
- **Soil:** 925 raw_counts, valid; the percentage says "Calibration needed".
- **Freshness:** both readings show STALE, age 1 d 22 h. No earlier-boot label appears. That is expected, because the readings are from the current boot.
- **Latest-failed rows:** both say "none in this run".
- **Exporter:** snapshot #8754, updated 0 seconds ago.
- **Processes:** all exited; light has 1 restart, hub and soil 0.
- **Historical label:** the page explicitly says these are historical readings, not live measurements.

**Unchecked (still pending):**
- the certificate fingerprint comparison;
- console errors;
- a refused `plantmonitor` Cockpit login;
- the exporter-stop banner and its recovery.

**Automated coverage, not a substitute for a browser observation:**
- earlier-boot STALE: Node `freshness: a reading from an earlier boot is STALE, never current`;
- the dead exporter: `a dead exporter never leaves a reading CURRENT`;
- failed rows: Python `test_failed_attempt_keeps_the_last_valid_reading` and Node `a failed attempt shows its cause, never a value`.

**Michael:** his LAN observations, his written confirmation of the relayed agreements and his re-review are pending. They must come from him.

### Round 11 addendum: browser console (Jesse, Tailscale; as he reported it)

The console check is **not clean**. Jesse reported two errors; the dashboard still renders and its snapshot updates.

**Errors reported:**
1. Repeated "Permissions policy violation: unload is not allowed in this document", from `cockpit.js:6` and `shell.js:104`.
2. A 404 for `shell/assets/fonts/RedHatText/RedHatTextVF.woff2`, requested by `shell.min.css:1`.

**Where they come from:**
- **Our page is ruled out by inspection.** `interface/cockpit/plant-monitor/` has no `unload` or `beforeunload` handler, no `@font-face` rule and no font URL. Its CSS only names "Red Hat Text" in a `font-family` list, and that fetches nothing. The page's only Cockpit file is `../base1/cockpit.js`, Cockpit's own library, which every Cockpit page loads.
- **Both errors therefore come from files of the installed Cockpit package:**
  - `cockpit.js` is the library just mentioned;
  - `shell.js` and `shell.min.css` belong to the outer shell, not our iframe.
- **Not yet confirmed on the Pi:** which package and version owns them; whether the font file is missing from the package or only from that path; and the browser's name and version. A read-only check is pending.

**Impact (assessment):**
- **Unload:** Chromium-based browsers are phasing out `unload` handlers, and the browser blocks them in this document. The handlers then don't run when the page closes. Cockpit's channels still end when the WebSocket closes. The page's read-only behavior, its freshness rules and the CURRENT/STALE logic don't rely on `unload`.
- **Font:** the shell falls back to another font. This is cosmetic only.
- **Neither is a security problem.** No security policy is weakened to hide them: there is no `Permissions-Policy` override, and no package upgrade just to hide warnings.

## Round 12: exporter-stop check on the Pi, and the three page findings (2026-12-08)

**Jesse's report of `pm-pr41-final-check.sh`** (the agent did not see the log):
- **Script:** exit 0; the exporter was restored.
- **Preservation:** passed, with all 10 manifest entries matching.

**Findings he reported:**
1. **The script's "snapshot updating again" PASS was invalid.** It compared a `FileNotFoundError` traceback with seq 3. systemd deletes the runtime directory when the exporter stops, so the file was still missing right after the start, and a traceback "differs" from a number. That PASS is withdrawn. The exporter recovery is supported only by Jesse's observation that the page repopulated.
   - **Fix:** in the private script, `read_seq` accepts only valid JSON with a non-negative integer `seq`. `wait_seq` waits up to 60 s for a first valid value, then up to 30 s for a strictly larger one.
   - **Tested** with a missing file, a partial write, a string, a boolean, a valid value, a timeout, and a value that changes or appears.
2. **After the restart, the page showed snapshot #7 and the product inactive/dead, while the process rows said running.**
   - **Cause:** the exporter replays the supervisor log from the start over several ticks. Partway through, the replayed state is "running" (`child_start` and `heartbeat_first` have been read, but not the later `child_exit` lines). The snapshot already flags this as `logs.supervisor.catching_up`, but the page did not use the flag for process rows.
   - **Fix (page only):**
     - While the supervisor log is catching up, every process row shows "catching up", with the replayed state in brackets, and a note says the rows are history so far.
     - When the product unit is inactive, failed or waiting to restart after a crash, a live log state (running, starting, degraded, hung) shows as "not running".
     - While the exporter is not current, a live log state shows as "unknown".
3. **While the exporter was stopped, the page showed UNKNOWN / CHECKING EXPORTER and "snapshot file not found", not the expected banner.**
   - **Cause:** with the file gone and no snapshot in memory (for example, after a reload), the page had no banner for that case. The README's expectation was wrong.
   - **Fix:** a missing snapshot file now shows "EXPORTER NOT RUNNING" and a banner saying the exporter is not running and nothing on the page is current. Other read errors show "EXPORTER UNREADABLE". The README step now matches.

**Tests:** eight new Node tests cover catch-up, the unit override, unit states (including auto-restart), an exporter that is not current, the replayed log state, and the missing-file and other exporter statuses. Each rule was removed in turn in a scratch copy; the tests caught all seven removals.

**Fresh-context focused review:** no blockers. Two should-fix items, both fixed:
- process rows could still show a green "running" from an old snapshot while the exporter was down and the product unit active;
- a crashed product unit waiting to restart (`activating/auto-restart`) still showed "running".

Five nits, all fixed. A re-check was clean.

**Results:** `make`, `make test`, the sandbox check, lint, Python 47/47 and Node 36/36 all pass.

**Not changed:** the exporter, its unit, the product and the soak evidence. The `catching_up` flag already existed and has Python tests.

**Still observed (unchanged):** the `unload` permissions-policy warnings and the 404 for the shell's font. The package-ownership output of step 0 has not been pasted, so it isn't verified yet.

**Still unconfirmed:**
- the certificate fingerprint comparison (pressing Enter at the pause is not evidence of it);
- the refused `plantmonitor` login (not reported).

**Michael:** his LAN observations, written confirmation and re-review are pending.

## Round 13: Jesse's final browser checks and preservation at `5b56de5` (2026-12-08, as he reported them)

The agent saw none of these logs. Everything below is Jesse's report.

**Deployment:** the page-only redeploy of `5b56de5` (`pm-pr41-page-recheck-5b56de5.sh`) was run. Its log records the structured exporter-stop step as **skipped**.

**Browser, Jesse over Tailscale as the viewer account:**
- **Certificate:** the browser's SHA-256 fingerprint matched the Pi's exactly.
- **Product-account login:** Cockpit refused `plantmonitor` with "Permission denied"; the journal shows `pam_listfile` refused the account.
- **After the redeploy:** the CHECKING EXPORTER badge cleared after waiting, and snapshot #239 showed "updated 0 seconds ago".
  - The product stayed inactive (dead) and disabled, and every historical process row showed exited.
  - Light read 644.167 lux, "moderate", STALE; soil read 925 raw_counts, "Calibration needed", STALE. Both latest-failed rows showed "none in this run".
- **Exporter stop and recovery, a manual check done afterwards:**
  - the exporter-stop banner appeared, and it cleared after the restart;
  - the catch-up rows were explicitly labeled as history;
  - the readings stayed STALE and the product stayed inactive.
  
  Transition times were not measured. There is no script log of this stop and start, and an earlier attempt's screenshot was lost. This is recorded as Jesse's observation, not as a structured script PASS.

**Final preservation:** after the manual stop and recovery, `pm-pr41-preserve.sh` (sha256 3d2112cd…870f) ran with 0 failures, exit 0. Only that summary was reported, not the full output. Its checks:
- product disabled and inactive; the exporter active, with its snapshot seq increasing;
- access times, file state, the v0.1.0 checkout, the `storage-dump` hash and the soak manifest unchanged.

**Jesse's browser checks are complete.** Every item on the checklist has been observed by him.

**Remaining limitations:**
- **Console: not clean.** The `unload` permissions-policy warnings (`cockpit.js`, `shell.js`) and the 404 for the shell's `RedHatTextVF.woff2` remain.
  - Our page has no `unload` handler and no font URL, so it is ruled out.
  - The package attribution on the Pi is unverified: the step 0 output was never pasted. Impact is not assessed beyond "the page renders and updates".
  - No browser policy was weakened and no package was changed.
- **Access policy:**
  - Cockpit listens on the LAN, so any LAN device can reach its login page, protected only by the password.
  - The viewer account can still log in over SSH with a password.
  - Which tailnet's policy covers the Pi is not established.
- **Memory:** measured only, not enforced by a cgroup limit (`cgroup_disable=memory`). The exporter's unit is runtime-only.
- **Unrecorded values:** the measured values of the `d374039` retest. Several deployment logs (readings, page) were not seen, and those deployments are in place only by inference.
- **Michael:** his LAN browser observations, his written confirmation of the relayed agreements, and his re-review are pending. They must come from him.

## Round 14: evidence reconciliation from three Pi logs (2026-12-08, as Jesse reported them)

Jesse reported the contents of three full Pi logs, which he had supplied
elsewhere. **The agent has not seen these logs**: they are not on the
development machine or in this session. Only Jesse's summaries below are
recorded, and no test was rerun.

- **`pm-pr41-readings-20261208-062338.txt`:** `a63255c` was deployed, the exporter was restarted, and the brief snapshot check and preservation passed; exit 0. This replaces "in place by inference" for the `a63255c` exporter.
- **`pm-pr41-retest-20261207-223415.txt`:** the `d374039` timing retest passed:
  - catch-up: 542.4 s;
  - longest snapshot gap: 8.1 s (`tools/pi_timing_check.py` fails above 15 s);
  - 878 snapshots without a `storage-dump` error;
  - 21,127 records; dump exit 0;
  - measured memory upper bound: 32.8 MiB against the 64 MiB budget, which is **NOT enforced** (`cgroup_disable=memory`).
  
  These replace "measured values not recorded" from rounds 7 and 13.
- **`pm-pr41-final-check-20261208-184106.txt`, step 0:**
  - it identified the Cockpit 337 packages that own the files behind the console errors;
  - it verified those packages unmodified;
  - it showed the font's installed path next to the path the shell's CSS requests.
  
  The summary names neither the packages nor the paths. This settles where the errors come from: Cockpit's own installed files, not our page. **The console is still not clean.** Attribution explains the errors but does not remove them, and the console check is not a pass. Impact as before: the `unload` handlers don't run on close, and the shell falls back to another font.

**Still not seen:** the `pm-pr41-page.sh` (`06c487b`) log. That page has been replaced by the `4d1f5e3` and `5b56de5` page-only redeploys.

**Still pending:**
- which tailnet's policy covers the Pi, and which devices may reach port 9090;
- Michael's LAN browser observations, his written confirmation of the relayed agreements, and his re-review and approval.

**Limitations unchanged:**
- the LAN login page is protected only by a password;
- the viewer account can log in over SSH with a password;
- memory is not cgroup-enforced;
- the exporter unit is runtime-only.

## Round 15: the three Pi logs, read directly (2026-12-08)

Jesse copied the original logs into his private notes folder, and the agent read them in full. They stay outside Git. No test was rerun and nothing was deployed.

| Log (SHA-256) | Script run (Pi local time, -06:00) |
|---|---|
| `pm-pr41-retest-20261207-223415.txt` (`d40f19a6…86fda1`) | `pm-pr41-retest.sh`, 2026-12-07 22:34 |
| `pm-pr41-readings-20261208-062338.txt` (`a3a4c1ba…a7092a`) | `pm-pr41-readings.sh`, 2026-12-08 06:23 |
| `pm-pr41-final-check-20261208-184106.txt` (`5d5209a9…6035e6`) | `pm-pr41-final-check.sh` at `4d1f5e3`, 2026-12-08 18:41 |

**Retest of `d374039`: confirmed.** The log ends "RESULT: 0 failed check(s)", with `pi_timing_check` reporting "0 failed, 0 not measured". It matches round 14.
- Phases: checkout; the `MODE=system` sandbox check (OK, every unit setting applied); page; runtime unit; the 900 s timing check; preservation (10/10 soak entries, `storage-dump` sha256 `87f9bf44…403f3`).
- Timing values:
  - first heartbeat 0.096 s after the start line;
  - catch-up 542.4 s;
  - longest seq gap 8.1 s;
  - snapshots kept advancing while dumps ran;
  - 878 snapshots with no dump error;
  - two dump runs seen; the last result was 1 file, 21,127 records, exit 0, 18.797 s;
  - `NRestarts=0`.
- Memory: an upper bound of 32.8 MiB, from main `VmHWM` 16,952 KiB plus dump `child_maxrss_kib` 16,592 KiB. Also `VmData` 20,124 KiB and `VmPeak` 163,360 KiB. The memory cgroup controller is off, so this is "NOT enforced on this kernel: measured only".
- The SSH inspection (information only) matches the recorded limitation: `plantviewer` can log in with a password over both addresses. It also shows that the product account `plantmonitor`, which has sudo, can log in with a password over SSH. This predates #41, which does not change it. Tailscale SSH is off (`RunSSH: false`).

**`a63255c` deployment: confirmed** ("RESULT: 0 failed check(s)").
- The page was reinstalled from `a63255c` (it replaced exactly `d374039`'s page). The runtime unit was identical, so it was left in place.
- Only the exporter was restarted, into a new invocation.
- A 180 s snapshot check: 25 seq changes, longest gap 7.1 s. The snapshot carried the new `last_valid`/`last_failed` fields, so the new exporter code was running. Preservation passed (10/10).
- **Correction to round 14:** the log reports 0 failed checks. It does not print the shell's exit status; exit 0 is Jesse's report.

**Final check at `4d1f5e3`, step 0: package and font attribution, confirmed.**
- **Installed packages:** `cockpit-bridge`, `cockpit-system` and `cockpit-ws`, all at 337-1+deb13u2. `dpkg --verify` reports all three unmodified.
- **`unload` warnings:**
  - `base1/cockpit.js.gz` belongs to `cockpit-bridge` and has 2 `unload` listeners;
  - `shell/shell.js.gz` belongs to `cockpit-system` and has 3.
  
  These match the console's `cockpit.js` and `shell.js` sources. Our page has none.
- **Font 404:** `shell/shell.css.gz` (`cockpit-system`) requests `url(./assets/fonts/RedHatText/RedHatTextVF.woff2)`, which is `shell/assets/fonts/…`.
  - No installed file has that path.
  - The file exists only as `/usr/share/cockpit/static/fonts/RedHatText/RedHatTextVF.woff2`, owned by `cockpit-ws`, and there are no symlinks.
  - It is a path mismatch between files of the installed packages. Whether it comes from upstream or from Debian's packaging is not established.
  - The log lists only the first 12 font URLs, sorted, so other font URLs in that CSS were not seen.
- **Conclusion:** the console is still **not clean**. Its causes are now attributed, not removed.

**Final check at `4d1f5e3`: other steps.** These were already recorded in round 12; the log adds one discrepancy.
- Step 1 checked the configuration: `plantmonitor` is listed in `/etc/cockpit/disallowed-users`. The certificate SHA-256 shown was `1B:98:AD:4B:CF:12:B5:26:D4:25:04:A7:58:25:D4:BA:04:2C:48:3F:5B:7F:3E:36:0E:7A:26:C2:A0:31:82:6F`.
- Step 3 stopped the exporter. Its "snapshot updating again" PASS compared a `FileNotFoundError` traceback with a number; this is the bogus PASS already withdrawn in round 12.
- **Discrepancy: the refused login.**
  - Step 4's journal shows two `pam_unix(cockpit:auth): authentication failure` lines for `user=plantmonitor` from a tailnet address, at 18:42:27 and 18:42:33. It shows no `pam_listfile` line.
  - The script's filter would have shown one, because it keeps lines containing `cockpit` and `plantmonitor`, and its 10-line limit was not reached.
  - So in this run, the journal does not show the `disallowed-users` rule refusing the account. It shows password authentication failing.
  - Round 13 records Jesse's report that the journal showed `pam_listfile` refusing the account. That came from the later `5b56de5` recheck, whose log (`pm-pr41-page-recheck-5b56de5.sh`'s output) has not been seen.
  - The refusal itself is not in doubt. What remains unverified by any log is that it came from `disallowed-users`.

**Still pending:**
- which tailnet's policy covers the Pi;
- Michael's LAN browser observations;
- his written confirmation of the relayed agreements;
- his re-review and approval.

## Round 16: the recheck and final preservation logs, read directly (2026-12-08)

Jesse copied two more original logs into his private notes folder, and the agent read them in full. They stay outside Git. No test was rerun and nothing was deployed. Both logs end "RESULT: 0 failed check(s)". Neither prints the wrapper's exit status: exit 0 is Jesse's terminal report.

| Log (SHA-256) | Script run (Pi local time, -06:00) |
|---|---|
| `pm-pr41-page-recheck-5b56de5-20261208-185839.txt` (`0c9bad16…37b879`) | `pm-pr41-page-recheck-5b56de5.sh`, 2026-12-08 18:58 |
| `pm-pr41-preserve-20261208-191803.txt` (`cc5130b1…f9a7d0`) | `pm-pr41-preserve.sh`, 2026-12-08 19:18 |

**Recheck at `5b56de5`: confirmed.**
- **Page:** reinstalled from `5b56de5`, replacing exactly `4d1f5e3`'s page, and verified. Neither account can write it.
- **Exporter:** not restarted: same invocation, `NRestarts` 0. Its code and unit are identical in `4d1f5e3` and `5b56de5`, and the snapshot seq advanced (144 → 145).
- **Certificate:** the fingerprint shown is the same as in round 15. That it matched in the browser is Jesse's report.
- **Login:** the journal at 19:02:43 shows `pam_listfile(cockpit:account): Refused user plantmonitor for service cockpit`, then `cockpit-session: user account access failed: 7 plantmonitor: Authentication failure`.
  - **This resolves round 15's discrepancy.** Here the account check (`pam_listfile` in the `account` stage, after the password was accepted) refused the account because of `/etc/cockpit/disallowed-users`.
  - In the 18:41 run, only `pam_unix` authentication failures were logged, so that attempt stopped at the password and never reached the account check.
- **Exporter stop:** step 3 is logged as "skipped: the exporter-stop check was not done", as round 13 recorded.
- **Preservation:** passed (10/10).

**Final preservation (19:18): confirmed.**
- The product was disabled and inactive; the exporter was active and not enabled; the snapshot seq advanced (39 → 40).
- Access times, file state, the `v0.1.0` checkout and the `storage-dump` sha256 were unchanged, and the soak manifest verified 10/10.
- Seq 39, lower than the recheck's 145, is consistent with the exporter having been restarted in between, by Jesse's manual stop and recovery. The log does not record that stop: the manual check's observations (banner shown and cleared, catch-up rows labelled as history, readings STALE, product inactive) remain Jesse's report, with no times measured.

**Still pending:**
- which tailnet's policy covers the Pi;
- Michael's LAN browser observations;
- his written confirmation of the relayed agreements;
- his re-review and approval.

## Round 17: LAN and Tailscale access, as Jesse reported them (2026-12-08)

No log was supplied, no test was rerun, and nothing was deployed.

- **Michael, over the LAN (relayed by Jesse):** Michael told Jesse he connected successfully through his LAN. This is Michael's result as Jesse relayed it, not Michael's own report on the PR.
  - **Not reported:** whether he logged in as the viewer account, what the page showed, the certificate, and any of the other browser checks. None of them is inferred.
  - His LAN browser check stays **pending**, as do his written confirmation of the relayed agreements and his re-review and approval.
- **Jesse, over Tailscale:** access works as intended. This confirms **connectivity** from Jesse's tailnet device, which his browser checks in rounds 11 to 13 already used. It does **not** verify:
  - which tailnet owns the Pi, or whose access policy applies;
  - which devices that policy allows to reach port 9090;
  - that unauthorized devices are denied.
  
  The tailnet-policy item stays **pending**.

## Round 18: Michael's LAN results, the merge of main (#43, #44), integration tests and a focused review (2026-12-09 UTC)

**Michael's LAN browser check: done, in his own words.** His comment on #41 (2026-12-09 04:03 UTC) says he logged in as `plantviewer` from his Mac over the Pi's local IP and saw:
- the light and soil readings, the STALE labels and the stopped service status;
- the recovery timeline, 21,127 stored records with 0 bad records, and recent logs.

He did **not** verify the certificate fingerprint or check the browser console. Jesse also relayed that Michael confirmed the LAN browser results. No further observations and no approval are inferred.

**Written confirmation of the access agreement.** The same comment says: "I'm good with both local Wi-Fi and optional Tailscale access as long as the plant monitor works offline."

**Soil percentage.** The "no percentage until calibrated" agreement is superseded by PR #44 (merged 2026-12-09 UTC), which adds a provisional estimate to the hub's advice line. Michael asked to update the old wording and to show the estimate "either here or in a follow-up PR". **Jesse chose a follow-up PR.** #41 keeps its Pi-tested page, and its README and design wording are updated.

**Merge of `main` (`b652296`).**
- The only conflict was in `promptlogs/JessePromptLog/PROMPTLOG.md`, where both sides had appended. Both were kept and nothing was dropped: the reviewer counted 467 + 30 = 497 lines and matched both sides' diffs.
- `main` changed no #41 file (`interface/`, `deploy/cockpit/`, `tests/interface/`, `tools/pi_timing_check.py`, `CLAUDE.md`). Its Makefile changes are comments only.
- The page is identical to `5b56de5`, and the exporter and unit to `a63255c`, which are the versions on the Pi. **No redeploy is needed**, and the Pi timing (round 15) and preservation (round 16) evidence carries over.

**Automated checks on the merged tree (desktop, WSL):**
- `make`, `make test` and `make asan` exit 0, with no sanitizer report.
- `make interface-test`: lint OK, Python 47/47, Node 36/36 (Windows `node.exe` v24).
- `sandbox_check.sh` `MODE=user`: OK.
- **Not run:** `make memcheck`, because Valgrind is not installed here (#44 reports it on the Pi). Also not run: the `MODE=system` sandbox check and Pi tests, since the deployed files are unchanged.

**Integration check (desktop).**
- A real advice line was produced by the merged hub code: a scratch copy of `test_hub` that saves the line from its estimate test, so the repository is unchanged. The line is 1,078 characters and SIMULATED, because the test's input is simulated.
- **Exporter:** `parse_line` reads all 37 fields, including `soil_moisture_estimate_pct=79`, `soil_moisture_band=MOIST`, `soil_moisture_refs=provisional` and the quoted note.
- **Page:** `relativeMoisture` still returns "Calibration needed (no measured dry and wet soil references)", and `soilInterpretation` returns the hub's median, references and note.
- **Result:** the page passes over the estimate safely and shows no percentage.
- **Caveat:** the Pi's product is `v0.1.0`, whose advice line has no estimate fields, so only this desktop check exercises the new fields.

**Focused review (fresh-context agent): no blockers.**
- **Clean:**
  - the exporter's 1,600-character parse limit against the longest possible advice line (about 1,454 characters);
  - new keys and quoted notes;
  - the 400-character log-view cut;
  - the advice keys the page reads (added to, never renamed);
  - the merge.
- **Should-fix, deferred:** the page's soil help text (`view.js`) says there is "no moisture percentage". That is still true for the Pi's `v0.1.0` hub, but not for `main`'s. Changing it would make the branch's page differ from the Pi-tested `5b56de5`, so it is recorded in the README and goes to the follow-up PR, which replaces the soil text.
- **Nits, fixed:** dates written as "2026-12-09 UTC"; one long README line reflowed. Michael's LAN details were checked word for word against his PR comment.

**Still pending:**
- the Tailscale owner and access policy;
- Michael's re-review and approval.

**Follow-up:** the PR for the estimate display.
