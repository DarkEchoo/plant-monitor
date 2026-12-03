# M4 soak recorder: Raspberry Pi results

**Date:** 2026-12-02. **Machine:** the project Raspberry Pi 3 B+ (`plant-monitor`), Linux 6.18.50-plantmonitor-va48 aarch64, cc (Debian 14.2.0-19) 14.2.0, valgrind-3.24.0. Boot ID `50cc84be-79de-456c-b433-0b805bb12437` for every run below.

These are the results of one short live run. They are not a soak and not a performance measurement. They show that the recorder works with the real processes and that its numbers agree with the other logs.

## Normal checks on the final tree

The final tree was run in a new folder, `~/plant-monitor-check.soak-00MsHS`, with no plant-* processes running:

| Command | Result |
|---|---|
| `make` | exit 0 |
| `make test` | exit 0; all 21 suites passed, including `test_soak_parse`, `test_soak_recorder` and `test_soak_linux` |
| `make asan` | exit 0; all suites passed under ASan and UBSan |
| `make memcheck` | exit 0; 44 valgrind reports, all `ERROR SUMMARY: 0 errors`, no definitely-lost bytes |

An earlier run in another folder is not counted:
- `make` failed there. `realpath` (added for review finding N12) is an XSI function that glibc declares only with `_XOPEN_SOURCE`, and the program could not be compiled on the Mac to catch that.
- That folder was also deleted while its later steps were still running.
- After the fix (`#define _XOPEN_SOURCE 700` in `soak_recorder_main.c`), all four checks were run again from the start in the new folder above.

## Live run with the real processes

**Setup:**
- Folder: `~/soak-smoke-20261202-htWRO0` (kept on the Pi).
- Processes: `plant-hub --data-dir data`, plus `plant-capture --sensor light` and `--sensor soil` on I2C bus 1 with `--hub-socket`, all at their default proposed rates.
- Logs: each program's text log was opened with `>>`.
- Recorder: `plant-soak-recorder --interval-s 10` with all three logs.
- Every process was started with `setsid`.

**Schedule:**
- At about 75 s, the light capture was killed with SIGKILL on purpose. It exited with status 137.
- About 12 s later, it was restarted.
- At about 188 s, both captures and then the hub were stopped with SIGTERM. All three exited 0.
- 11 s later, the recorder was stopped with SIGTERM and exited 0.
- No stderr output from any process. No plant-* processes were left afterwards.

**What the recorder logged (213 lines):**

| Check | Result |
|---|---|
| Start line | Boot ID, both clocks, the settings, and each log's size at start (`hub_log_start_bytes=1299`, light 442, soil 440: the programs started first) |
| Heartbeat | The first `sample` line came 0.26 ms after `start`, then every 10.000 s on `CLOCK_MONOTONIC` (20 intervals). The last interval was 8.2 s, because the SIGTERM ended a wait early. `late_wakeups=0` |
| Planned kill | `missing role=light` at sample 9, then `restart role=light old_pid=36293 old_start_ticks=21771716 pid=36302 start_ticks=21780419 missing_samples=1 restarts=1` at sample 10 |
| Process values at sample 19 | `cpu_pct_x100` was 9 for the hub and soil, and 0 for light. RSS was 1,408 to 1,540 kB; fds 5 to 8. CPU time is counted in 10 ms ticks (`ticks_per_s=100`), so at these loads it reads 0 or 10 ms. |
| After the stop | Samples 20 and 21 (final) show hub, light and soil `missing`. Then `stop reason=signal samples=21 boot_changed=0` |
| Labels | Every line after the logs were first read is `LIVE`. The start line is `UNKNOWN`, written before any log was read |

**Cross-checks against the other logs:**

| Count | Recorder | Other source |
|---|---|---|
| Hub `accepted` lines | `ev_accepted=23` | `storage-dump`: 24 records = 1 START + 19 light + 4 soil, `result=PASS`, 0 bad, 0 sequence breaks |
| Hub counters (one run) | `light_received=19 soil_received=4`, `valid=1` | The same as the dump |
| Light `sample` lines | `ev_sample=19` | 19 stored light records |
| Light counters (two runs) | `runs=2 sampled=17`, `valid=1` | The killed run's last `hub_counts` line said `sampled=6`, but it had logged 8 samples before the SIGKILL. The new run closed with `sampled=11`. 6 + 11 = 17, which is 2 below the 19 samples. The SIGKILL lost the counter values after the last periodic line, so the total is a lower bound, as designed. The line count is exact. |
| Soil counters | `sampled=4`, `ev_sample=4` | 4 stored soil records |
| Restart in the hub log | `ev_possible_gap=1` | The light reconnect after the restart |

## Not covered here

- **Long runs:** a run longer than 3.5 minutes, CPU load, and memory growth over time. Those are what the 48-hour soak measures.
- **The supervisor,** which does not exist yet.
- **A reboot,** for the `boot_changed=1` case. That case is tested only with a fake boot ID file.
