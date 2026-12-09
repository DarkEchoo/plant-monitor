# M5: soil-band display, fresh-context agent review

| Item | Value |
|---|---|
| Date | 2026-12-09 |
| Branch | `soil-band-display`, from `main` at `467b63f` |
| Reviewer | A fresh-context Claude Code agent, read-only. **This does not replace Michael's review.** |
| Scope | The staged diff: `interface/cockpit/plant-monitor/parse.js` and `view.js`, `tests/interface/parse.test.mjs` and `test_exporter.py`, `deploy/cockpit/README.md`, `docs/design.md`, `docs/reviews/M5-soil-band-external-evidence.md` |

## Round 1

The reviewer reported no blockers, 3 should-fix items and 4 nits. The reviewer's test runs passed: Node 39/39, Python 48/48, and `make test` exit 0. The reviewer was told not to run `make asan` while another process was running it.

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | should-fix | The page labelled a band "measured references" when `soil_moisture_refs=measured`. That field describes only the percentage's ends (`soil_estimate_refs_measured`), not the fixed band limits, so a future measured estimate would have made unmeasured band edges look measured. | **Fixed.** The band is always "provisional reference band, not a calibration of this soil", whatever `soil_moisture_refs` says. The test now checks `measured`, `null` and an unknown value all give that text. The README was updated to match. |
| 2 | should-fix | The evidence doc called `MOIST` "supported for our pot". M4's watered-soil median was 848, which is `HEALTHY_DAMP`, on the 849/850 edge, and M4 says 850 is not proven wet. | **Fixed.** It now says "not supported as a band, only as a reference point", with the 848 medians. |
| 3 | should-fix | "Ceiling near 1015–1023 on current firmware" mixed two kinds of evidence: an arithmetic bound from the firmware source, and readings taken on older or unknown firmware. | **Fixed** in the evidence doc, README and design doc. The 1023 is now an arithmetic bound from the firmware source from `3a39cd0` on, and about 1015 is a reading on older or unknown firmware. VERY_WET is "not established". |
| 4 | nit | `HEALTHY_DAMP` and "Estimate: healthy and damp." imply a health judgement, so they should be flagged alongside `NEEDS_WATER`. The reviewer confirmed that the page never shows `soil_moisture_note`. | **Flagged for Michael** in the evidence doc, §5. No analysis names or thresholds were changed. |
| 5 | nit | The band showed only in the soil row, which needs a valid sample, so a failed latest capture hid it. | **Fixed.** The band also shows in the hub-analysis notes, with the advice line's label and freshness. |
| 6 | nit | A known band with an impossible median shows "median unreadable". | **Kept.** It is flagged, not guessed. |
| 7 | nit | The list of hub test edges was incomplete (599, 600 and 650 were missing). | **Fixed.** It now reads "counts including …". |

Verified clean by the reviewer:
- the band names match `plant_moisture_band_name`;
- the hub's `none` handling;
- the old-hub fallback;
- no page-side classification;
- `textContent` rendering;
- the advice label and freshness on every hub-sourced band;
- the exporter pass-through;
- no tests weakened;
- `src/` and `include/` untouched.

## After the fixes (desktop, WSL)

- `make`: exit 0.
- `make test`: exit 0.
- `make interface-test NODE=<node v22.24.0>`: `lint_readonly: OK`, Python 48/48, Node 39/39.
- `view.js`: passes `node --check`.

The fixes were checked in Round 2 below.

## The intermittent `make asan` failure (unresolved)

**This branch changes no C file.** `git diff main --stat` lists only `interface/`, `tests/interface/`, `deploy/` and `docs/`, so the C test binaries are built from the same sources as `main`. That fact and the failure on unchanged `main` below, not later passing runs, are why these failures are not attributed to this branch.

**Exception to the green-state rule.** Jesse authorized committing this display-only change, and opening a draft PR, with this intermittent failure documented as an exception to CLAUDE.md's green-state rule (2026-12-09). The failure is **not resolved**, and no test was weakened.

**Captured failure (full log, desktop WSL).** A loop of plain `make asan` runs passed twice and failed on run 3 (about 40 s per run):

```
./build/asan/test_supervisor_linux
test_supervisor_linux: tests/test_supervisor_linux.c:2033: test_parent_death_race: Assertion `WEXITSTATUS(status) == SUPERVISOR_ORPHAN_EXIT_STATUS' failed.
make[1]: *** [Makefile:398: test] Aborted
make: *** [Makefile:405: asan] Error 2
```

An earlier failing run (the first `make asan` of this work) also exited 2. Its output was filtered through `grep | tail` and is lost, so which test failed there is unknown.

**What the assertion expects.** In `test_parent_death_race`, the supervisor is killed before its child sets its death signal. The orphaned child must exit 125 (`SUPERVISOR_ORPHAN_EXIT_STATUS`). Because the test is a child subreaper, it collects that orphan with `wait_any`, which returns the first child that can be reaped. Before that, `reap_lsan_strays` removes only LeakSanitizer tracer strays: children named `test-fake-child`, not in the fake-child registry, that exited 0 or were killed by SIGKILL.

**Instrumented runs.** A scratch copy of the test was built outside the repository, which was not changed. The command was `cc -std=c17 -Wall -Wextra -pedantic -Iinclude -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g <copy> src/supervisor/supervisor_linux.c src/supervisor/supervisor.c src/ipc/heartbeat.c`. That is the `make asan` flags without `-Werror`; the build log was not kept.

**How the copy differs from the real test:**
- Just before `wait_any`, it printed the first child that could be reaped (pid, status and `/proc` name), and then what `wait_any` returned.
- If that was not the orphan's exit 125, it reaped the next child into the same `status` variable.
- It changed `assert(WIFEXITED(status))` to `assert(WIFEXITED(status) || 1)`. This does not affect the conclusion: the status-4 children exited normally.

It ran 60 times as a standalone binary.

| First child that could be reaped at the race test | Runs |
|---|---|
| `test-fake-child`, exited 0 | 43 |
| `test-fake-child`, killed by SIGKILL | 9 |
| `test-fake-child`, **exited 4** | 1 |
| the orphan itself (exited 125) | 7 |

- In **run 38**, `wait_any` returned the first child seen: pid 16642, named `test-fake-child`, **exited with status 4**.
- In **run 54**, the first child seen was pid 20605, which exited 0. `wait_any` then returned **another child, pid 20628, that exited with status 4**. Its name was not recorded, because the diagnostic read the name only for the first child it saw.
- In both runs the orphan (supervisor pid + 1, exit 125) was the next child.
- The real test would have failed its assertion in both runs.
- The scratch copy "passed" only because its diagnostic code reaped the next child into `status` before the assertion. **The mechanism therefore reproduced in 2 of 60 runs.** The runs' exit codes do not show it.

**What is established, from run 38:** `wait_any` can return an unexpected child named `test-fake-child`, whether registered or not is unknown, whose exit status (4) the stray filter does not accept. It is returned in place of the orphan the test waits for. Run 54 shows another exit-4 child returned the same way, name not recorded.

**Not established:**
- **Where status 4 comes from.** `tests/fake_child.c` has no literal exit 4. It may be a LeakSanitizer tracer that ended another way, or a fake child from an earlier test.
- **Whether those children were in the fake-child registry:**
  - Run 38: the field was lost, because the `/proc` name ends in a newline, which split the line.
  - Run 54: it was never collected for the status-4 child.
- **Whether the captured `make asan` failure had this same cause.** The real test does not print the status it got.

### On unchanged `main`

**Setup:**
- Commit `467b63f`, in a clean detached worktree (`git status` empty) outside this clone.
- Plain `make asan`, at most 30 runs, stopping at the first failure. Run because Jesse asked for evidence from unchanged `main`.

**Result:** runs 1–6 exited 0, and **run 7 exited 2**:

```
./build/asan/test_soak_linux
test_soak_linux: tests/test_soak_linux.c:138: test_real_process: Assertion `strncmp(strstr(line, "state="), "state=S", 7) == 0' failed.
make[1]: *** [Makefile:392: test] Aborted
make: *** [Makefile:405: asan] Error 2
```

**What this shows:**
- A **second, different** intermittent ASan failure, observed on unchanged `main` itself.
- `test_real_process` samples a live fake hub and expects its `/proc` state to be `S` (sleeping). The state it actually saw is not printed, so the cause is **not established**.
- This fits the first lost failure of this work, whose last reported pass was `test_soak_recorder`, the test run just before `test_soak_linux`. That is consistent with it, not proof.

**What it does not show:** the `test_supervisor_linux` race was not seen on the `main` worktree in these 7 runs. Its presence on `main` is inferred from the identical C sources, not observed.

**Status:** both failures are **unresolved**:
- `test_supervisor_linux` `test_parent_death_race`: seen on this branch's build, whose C sources are identical to `main`'s.
- `test_soak_linux` `test_real_process`: seen on unchanged `main`.

Neither is fixed here. Any C test fix goes in a separate PR. No loops beyond those recorded were run.

**Suggested next step, a separate PR in the shared `tests/` code:**
1. Make both assertions report what they got: the pid, process name and status in the supervisor test, and the `state=` value in the soak test.
2. Before changing the stray filter, find what exits 4. Before changing the soak test, find which state it saw.
3. Do not loosen the check to accept any status.

## Round 2: focused review of the fixes

A fresh-context agent reviewed the Round 1 fixes and this record against the raw logs, read-only (it did not run `make asan`). It reported **no blockers**.

**Round 1 fixes:** fixes 1, 2, 3, 5 and 7 are correct and complete, and the flag for Michael (nit 4) is in place. None introduced a code problem.

**Its runs:**
- `make`: exit 0.
- `make test`: exit 0.
- Node: 39/39.
- Python: 48 OK.
- `node --check view.js`: OK.

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | should-fix | The record named runs 38 and 54 as returning a `test-fake-child`, but the name was recorded only in run 38. | **Fixed.** Run 54 now says "another child … name not recorded". |
| 2 | should-fix | "stray `test-fake-child`" assumed the child was an unregistered tracer. | **Fixed.** Now "an unexpected child named `test-fake-child`, whether registered or not is unknown". |
| 3 | nit | The registry field was lost differently in runs 38 and 54. | **Fixed.** Both causes are stated. |
| 4 | nit | The changed `WIFEXITED` assertion and the build flags of the scratch copy were not disclosed. | **Fixed.** Both are disclosed, including that the build log was not kept. |
| 5 | nit | "Present on `main`" was an inference. | **Fixed.** `make asan` was then run on unchanged `main` (see above). It failed in `test_soak_linux`, not in the supervisor race. Both are recorded, with what was observed kept apart from what was inferred. |
| 6 | nit | The "no second round" line would go stale. | **Fixed.** That line now points here. |
| 7 | nit | The page's soil note keys on the band being present, so a hub built between #44 and #49 would be told it has a dry threshold. | **Kept.** No such hub was ever deployed. The suggested signal (`soil_dry_threshold` in `uncalibrated`) would not tell the hubs apart: `v0.1.0`'s `uncalibrated_list` lists it when no threshold is set, and `main`'s lists it while the threshold is not measured. |
