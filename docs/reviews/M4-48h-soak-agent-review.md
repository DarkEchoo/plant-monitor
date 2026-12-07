# M4: 48-hour soak results: fresh-context agent review

Date: 2026-12-06, 19:58:44 to 19:59:50 CST (about 66 s). Branch
`michael/soak-48h-results`, uncommitted, from main at c6a0bca.
Reviewer: a fresh-context Claude agent, started by Claude Code at
Michael's request, read-only, with no network and no SSH. Its transcript
is `agent-a778ba758289cb18f.jsonl` (in PR #40). This review does not
replace Jesse's review of the PR.

**This was a spot-check, not a full check of every number.** The agent
made five tool calls, listed below: four shell commands, plus one `Read`
of the first command's output, which was too long (30.8 KB) to show at
once. Jesse's count of four is the four shell commands. It then returned
its report. Some of the values it called correct
(durations, the fault timeline's time differences) were worked out from
numbers it read in the doc and the note, not recomputed with a separate
command.

## What it was given

- `docs/reviews/M4-48h-soak-pi-results.md` and the four files in
  `docs/reviews/M4-48h-soak-evidence/` (report, its stderr, the
  fault-injection note, the manifest).
- The Mac copy of the raw logs,
  `~/CS370/plant-monitor-evidence/soak-20261204-173359/`.
- The context: the 48-hour window, the recorder stop time, and the fault
  injected after the window.
- Six things to check: every number against the evidence, the
  window/fault wording, the two findings, the hashes, overclaims and
  private data, and the raw-log plan.

## What it actually checked (its five tool calls, four of them shell commands)

1. Read the results doc, listed the evidence folder, and printed the
   report, the note and the manifest.
2. Read the rest of that output, which had been too long to show at once.
3. Hashed the four evidence files, listed the Mac copy, and ran
   `shasum -a 256 -c` on the manifest with the Pi paths mapped to the Mac
   folders.
4. One pass over `supervisor.log`: every non-status line, the number of
   status lines, and how many status lines after the `child_exit` read
   `running=3` and `restarts=1 degraded=0 hangs=0`.
5. One pass over `recorder.log` and the capture and hub logs: samples
   without `matched=4`, recorder samples around 18:10, `restarts=` values
   by PID, light and soil `sample` lines without `valid=1`, the last
   lines of `hub.log`, and the captures' `exit` and `hub_disconnect`
   lines.

**Not checked:** the storage file (`plant-0000000000000001.log`), the
whole of `hub.log`, light and soil reading counts or spacing, and the
report's numbers beyond comparing them with the report file itself.

## Findings and how each was handled

All were fixed before the doc was first committed (`6ab52c0`, 20:00 CST).

| # | Severity | Finding | Handling |
|---|---|---|---|
| 1 | medium | The doc said the manifest covered every raw file and that `shasum -c` "passed for every file". The manifest has 10 entries and does not list `hub.lock`. The note and stderr hashes can't be backed by the manifest either. | Fixed: the doc says what the manifest does and doesn't list, and that `hub.lock`, the stderr, the note and the manifest were compared with the Pi by hash. |
| 2 | low | "(17:33:59 to 17:33:59)" had no dates. | Fixed: full dates and CST. |
| 3 | low | "recorded normally for the remaining 1 h 34 min": that is the time to the recorder stop. The light capture ran until the service stop (about 1 h 36 min). | Fixed: both times are given. |
| 4 | low | "The hub's last lines" left out the `advice trigger=close` line between `final_counts` and `exit`. | Fixed: "closing lines include". |
| 5 | low | Nothing committed backed the 18:10 checks; the note starts at the kill. | Fixed: the doc says these checks came from Claude Code's session transcript and match the raw `recorder.log` and `supervisor.log`, and gives the sample-2,918 time (18:10:59). |
| 6 | plan | The raw-log plan's manifest check didn't cover `hub.lock`, the note or the stderr. | Fixed: step 2 compares them with the hashes in the doc. |
| 7 | plan | macOS `tar` can add `._*` files and extended attributes. It also suggested `-C` so the archive paths are fixed. | Fixed: `COPYFILE_DISABLE=1 tar --no-xattrs`, run after `cd ~/CS370/plant-monitor-evidence` instead of `-C`, which gives the same archive paths. |
| 8 | plan | The check had to run from the unpacked top folder with the path mapping. | Fixed: step 2 says so. |

The agent reported no invented or wrong measurement, and no private data
(no IP addresses, emails or secrets).

## Found later, in Jesse's review (not by the agent)

- "Result: passed" had no agreed pass/fail limits behind it. Changed to
  the measured results, saying no limits were set beforehand.
- "577 heartbeats by the stop" changed to "577 readings": the restarted
  light capture logged readings `seq=1` to `seq=577`.
- This review file was missing, and the PR description overstated what
  the agent checked. Both are corrected.
