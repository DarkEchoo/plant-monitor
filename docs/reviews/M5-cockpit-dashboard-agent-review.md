# M5 read-only Cockpit page: fresh-context agent review

**Change reviewed:** an optional, read-only Cockpit monitoring page for the
plant monitor, on branch `cockpit-dashboard` (based on `2ac298a`).
- New: `interface/exporter/plant_monitor_view.py`,
  `interface/cockpit/plant-monitor/` (page), `deploy/cockpit/` (exporter
  unit, listen example, README) and `tests/interface/`.
- Changed: `Makefile` (new `interface-test` target, separate from
  `make test`), `docs/design.md` (one bullet recording the Tailscale-only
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
