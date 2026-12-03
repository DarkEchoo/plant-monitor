# M4 storage recovery: checks and live restart test on the Raspberry Pi

| Item | Value |
|---|---|
| Run | 2026-12-03 03:51–03:56 UTC (Pi clock, `NTPSynchronized=yes`) |
| Who | Claude Code over SSH, at Michael's request. Nobody was at the Pi. |
| Tree | Branch `michael/storage-recovery`, uncommitted at test time, on `origin/main` `3fb5df407d74c8254aa475f610df44db9831f6c0`. The tested diff's SHA-256 starts `ca98cbe530b72ece`. The commit adds only this file to it. |
| Hardware | Raspberry Pi 3 Model B Plus Rev 1.4, aarch64; bus 1; BH1750 `0x23`; soil sensor `0x36` |
| Raw evidence | Kept privately on the Pi as `evidence.tar.gz` (SHA-256 `7dd6b79c3bc4098b6d68bbf77d478183e85eb2a0daf7b3014a8f7ee90414b157`). Not in this repository. |

This file is a summary written only from the saved `.out`, `.err` and `.exit` files, `notes.txt` and `crosscheck.out`. User names, home paths, the hostname and network details are left out on purpose.

## Normal checks (new folder, final tree)

| Check | Exit | Observation |
|---|---|---|
| `make` | 0 | Empty stderr |
| `make test` | 0 | All 18 test binaries passed, including the new `test_storage_recovery` and the new restart tests in `test_hub` and `test_hub_linux` |
| `make asan` | 0 | All 18 passed under ASan and UBSan, with no sanitizer reports |
| `make memcheck` | 0 | Valgrind 3.24.0: 0 errors in 38 of 38 reports (the forked hub tests add reports), and all heap blocks freed every time |

**Mutation check.** 14 bugs were planted one at a time in a scratch copy, and a test caught all 14:
- **Recovery:**
  - a truncation point one record short;
  - no sync of the kept file;
  - stopping at the first damage;
  - no sequence-index check;
  - no damaged-end bound, and the bound off by one;
  - no refusal for a file with no valid record;
  - no SIMULATED check;
  - no `EINTR` retry on `ftruncate`.
- **Hub:**
  - the recovered sequence ignored;
  - a recovery refusal ignored;
  - a writer-open failure ignored (review S1);
  - `damaged_end_offset` printed on any refusal (review S2);
  - stale start times on the lines after recovery (F1).

**Recovery time.** These runs use synthetic SIMULATED logs, labelled as such, with a warm page cache. They were rerun on 2026-12-03 at 04:01 UTC in the kept check folder (`evidence/n3-timing/`, packed as `n3-timing.tar.gz`, SHA-256 `b509e6646c952ebfd0dd893450a0e65609627e9cbcd4411098f7de3c8b2ca03d`; the generated logs are left out and can be rebuilt with its `make_sim_log.py`). The first timing run's raw files were deleted by mistake during cleanup, and its numbers agree with these. Two hub starts per size, measured two ways:

| Records | Log size | Launch to `listening` | Hub's `hub_start` to first `heartbeat` |
|---|---|---|---|
| 20,000 (about one 48-hour soak) | 0.96 MB | 205 / 206 ms | 175 / 176 ms |
| 200,000 | 9.6 MB | 1,782 / 1,818 ms | 1,750 / 1,786 ms |
| 1,000,000 | 48 MB | 8,830 / 8,801 ms | 8,806 / 8,771 ms |

The last column also checks the F1 fix on the Pi: before it, the hub's own lines put the first heartbeat at the start time (0 ms), and now they show the real recovery time. Every run exited 0 with empty stderr.

Cold-cache times were not measured, because dropping the cache needs sudo.

## Live restart test: both real sensors, one data folder

Default PROPOSED rates: light every 10 s, soil every 60 s.

| Step | Exit | Observation |
|---|---|---|
| scan / `sensor-diag` | 0 / 0 | Only `0x23` and `0x36` found; `PASS 6/6` |
| hub-1, new folder; captures-1 for 70 s, then a clean stop | 0 (captures 0, 0) | `store_recovery size_bytes=0 … next_sequence=1`. Sequences 1–11 saved: START plus 10 readings. |
| hub-2, clean restart on the same folder; captures-2 started | 0 | `store_recovery size_bytes=528 valid_records=11 … last_valid_sequence=11 next_sequence=12`. START at 12, readings saved at 13–21. |
| hub-2 stopped alone with SIGTERM; captures-2 kept running for 8 s | — | Light logged one `hub_drop … reason=connect_failed … errno=2` (no socket while the hub was down). Each capture reconnected (`connects=3`, `resends=2`). |
| hub-3, restart on the same folder | 137 (SIGKILL after 65 s) | `store_recovery size_bytes=1008 valid_records=21 … next_sequence=22`. START at 22 was synced; it accepted 7 readings that were still in its batch when killed. The socket was left behind. |
| hub-4, restart right after the crash | 0 | `store_recovery size_bytes=1056 valid_records=22 … next_sequence=23`. The stale socket was replaced. START at 23, readings saved at 24–31. |
| captures-2 stopped, then hub-4 | 0, 0 / 0 | No `plant-*` process left. The socket was removed and the lock file kept. |
| `storage-dump` of the one log | 0 | `records=31 simulated_records=0 start=4 light=22 light_valid=22 soil=5 soil_valid=5 bad=0 sequence_breaks=0 partial_tail_bytes=0 result=PASS` |
| stderr / labels | — | Every `.err` file is empty, and every hub, capture and dump line starts `LIVE`. |

### Every reading accounted for (`crosscheck.out`)

- **Stored readings:** all 27 equal exactly one capture `sample` line, matching on sensor, source sequence, value, `wall_ns` and `mono_ns`.
- **Not stored:** 8 of the 35 capture samples, each with a logged reason and none unexplained:
  - light source sequence 8 (captures-2) was dropped by the capture while the hub was down;
  - light 9–14 and soil 3 (captures-2) were accepted by hub-3 and lost in its SIGKILL.
- **Expected loss:** the SIGKILL loss is what "Where readings wait" predicts for a kill (the writer batch is lost). Hub-3 had numbered those 7 readings 23–29. They were never saved, so hub-4's recovery continued at 23 and reused those numbers for its START and new readings. That is the "reused numbers" case in the design, and the file still has no sequence break.

### Torn write on a deliberately damaged copy

This ran on a **copy** in its own folder, `damaged-copy/`, never on the real log. Byte 272 (inside record index 5) was flipped and 30 zero bytes were appended.

| Step | Exit | Observation |
|---|---|---|
| `storage-dump` before | 1 | `bad=1 … partial_tail_bytes=30 result=FAIL` |
| hub-5 on the copy (LIVE mode, no captures) | 0 | `store_recovery size_bytes=1518 valid_records=30 skipped_records=1 first_skipped_offset=240 damaged_end_offset=1488 removed_bytes=30 last_valid_sequence=31 next_sequence=32` |
| `storage-dump` after | 1 | `records=32 start=5 bad=1 sequence_breaks=0 partial_tail_bytes=0 result=FAIL`. The damaged middle record is kept in place, as designed, so the dump still counts it. |

## Deviations and limits

- **Not tested:** a real power loss or a real torn write. The damaged copy imitates one.
- **Clock trust:** the clock was synchronized, so every record has `clock_untrusted=0`. Behaviour with networking disconnected was not tested here.
- **Short run:** minutes, not the 48-hour test.
- **Physical setup:** not observed. The readings show capture and storage worked, not how the sensors respond to light or moisture.
- **Machine load:** no leftover processes were running during these runs (checked before starting).
