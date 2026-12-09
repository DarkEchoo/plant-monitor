# M5: Pi deployment plan for soil bands (#52), fresh-context agent review

| Item | Value |
|---|---|
| Date | 2026-12-09 |
| Branch | `soil-band-deploy-plan`, from `main` at `5b97664` (#51 merged) |
| Reviewer | A fresh-context Claude Code agent, read-only. **This does not replace Michael's review.** |
| Scope | `deploy/cockpit/README.md` ("Showing soil bands on the Pi"), `deploy/systemd/plant-monitor-v0.2.0.conf`, `deploy/systemd/README.md`, `docs/index.html`, `promptlogs/JessePromptLog/PROMPTLOG.md` |

**Nothing was deployed.** The plan is for Michael to run on the Pi with sudo, after merge.

## Findings

The reviewer found **no blockers**. It reported 4 should-fix items, each of which could stop Michael's run partway, and 5 nits.

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | should-fix | Tagging "the merged commit" could hit #51's merge (`5b97664`), which lacks the drop-in, so step 4 fails. | **Fixed.** The tag goes on #52's merge or later, checked with `git cat-file -e v0.2.0:deploy/systemd/plant-monitor-v0.2.0.conf`. |
| 2 | should-fix | The rollback moved the folder while the exporter still held it. It also did not cover a failure before any v0.2.0 folder exists. | **Fixed.** The exporter is stopped first; the folder is moved "only if it exists"; the exporter is started again only once a folder exists. |
| 3 | should-fix | The rollback started a fresh `v0.1.0` run, but the product has been stopped since the soak. | **Fixed.** The rollback ends with the drop-in removed and the product disabled. Restarting `v0.1.0` is a separate decision. The plan's opening now says the product is stopped. |
| 4 | should-fix | The exporter unit is runtime-only (#41), so a reboot removes it and step 3's `stop` would fail. | **Fixed.** A new step 0 checks the unit and points to "Install after merge" if it is missing. |
| n1 | nit | Evidence step 5 (record `STAMP` in `docs/hardware-acceptance.md`) was left out. | **Fixed.** The plan now runs steps 1–5. |
| n2 | nit | The checksum pass can change access times. | **Fixed.** There is an optional access-time record before the pass, and the plan says checksums verify contents only. |
| n3 | nit | `Documentation=` still pointed at the `v0.1.0` checkout. | **Fixed.** The drop-in resets and repoints it. |
| n4 | nit | A 4-minute wait leaves little margin if the first reading is dropped. | **Fixed.** Now 4–5 minutes, plus 2 more if the band is `none`. |
| n5 | nit | The site said "support only"; the evidence review says "only loosely". | **Fixed.** Now "only loose support". |

## Verified by the reviewer
- **The drop-in:**
  - it differs from the unit's `ExecStart=` only in the 4 build paths;
  - `systemd-analyze verify` exits 0 with it (systemd 259);
  - the negative control without the empty `ExecStart=` is refused, exit 1.
- **Every expected count and path matches the code:** `heartbeat_first` 3; `pgrep` 4; the drop-in grep 4; `run/hub.log`; the `LIVE` label first; 3 soil readings in 10 minutes; `WATER` at 353–500.
- **Compatibility since `v0.1.0`:**
  - every storage and IPC change is comments only, so `v0.1.0`'s `storage-dump` and a rollback hub can read the new logs;
  - the exporter is unchanged since `a63255c`.
- **Ordering:** the exporter is stopped before the folder moves and started after the product, and `StateDirectory=` recreates the folders.
- **Nothing removed or changed:** the plan never rebuilds `~/plant-monitor`, edits the unit, or deletes evidence.
- **Tests:** `make` and `make test` exit 0.

## After the fixes (desktop, WSL)
- `systemd-analyze verify` with the drop-in exits 0, and the `ExecStart` diff is still only the 4 build paths.
- `make`, `make test` and `make interface-test`: see the PR.
- The fixes have not had a second agent round.
