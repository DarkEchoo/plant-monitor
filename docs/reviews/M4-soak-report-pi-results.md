# M4 soak report: Raspberry Pi results

These are the checks of `plant-soak-report` on the project Raspberry Pi, and one run of the report on the logs of the #28 live run. The report only reads files. No sensor program, I2C device or capture process was started for these results.

**Machine:** Raspberry Pi 3 Model B+, `Linux 6.18.50-plantmonitor-va48 aarch64`, gcc 14.2.0 (Debian 14.2.0-19), valgrind 3.24.0. **Date:** 2026-12-03.

## Build and test checks

Folder: `~/plant-monitor-check.report3-LYG0Rv`, new and made with `mktemp -d` under the home folder. The tree was copied from the working copy (tracked and new files, without `transcripts/`).

| Check | Result |
|---|---|
| `make` | exit 0 |
| `make test` | exit 0; all 23 suites passed, including `test_soak_report` and `test_soak_report_main` |
| `make asan` | exit 0; the same 23 suites under AddressSanitizer and UndefinedBehaviorSanitizer |
| `make memcheck` | exit 0; 46 valgrind summaries (with `--trace-children=yes` for the program test), all `0 errors` |

**Earlier runs:**
- **First run** (`~/plant-monitor-check.report1-gLMoRq`): `make asan` failed with `report.c: runtime error: null pointer passed as argument 1`. `qsort` was called with 0 elements on an array that had never been allocated. Fixed by skipping `qsort` when there is nothing to sort.
- **Second run** (`~/plant-monitor-check.report2-sM5knb`): after the review fixes, all four checks passed. The report on the live logs then showed the planned-total bug below.
- **Third run** (`~/plant-monitor-check.report3-LYG0Rv`): after that fix, all four checks were run again from the start in a new folder. Those are the results above.

## The report on the #28 live run

**Inputs:** the folder `~/soak-smoke-20261202-htWRO0`, kept from #28. That run had:
- the hub and both captures on the real sensors, at 10 s light and 60 s soil, plus the recorder every 10 s;
- the light capture killed with SIGKILL at about 75 s and restarted about 12 s later;
- a stop with SIGTERM at about 188 s.

**Command (run in the check folder):**

```
./build/plant-soak-report --recorder-log $S/rec/recorder.log --hub-log $S/hub.log \
    --light-log $S/light.log --soil-log $S/soil.log \
    --store $S/data/plant-0000000000000001.log
```

The exit status was 0, with nothing on stderr. Full output, with the home folder shortened to `~`:

```
LIVE report=inputs input=recorder file=~/soak-smoke-20261202-htWRO0/rec/recorder.log status=ok lines=213 live=212 simulated=0 unknown_label=1 unlabeled=0
LIVE report=inputs input=hub file=~/soak-smoke-20261202-htWRO0/hub.log status=ok lines=67 live=67 simulated=0 unknown_label=0 unlabeled=0
LIVE report=inputs input=light file=~/soak-smoke-20261202-htWRO0/light.log status=ok lines=47 live=47 simulated=0 unknown_label=0 unlabeled=0
LIVE report=inputs input=soil file=~/soak-smoke-20261202-htWRO0/soil.log status=ok lines=31 live=31 simulated=0 unknown_label=0 unlabeled=0
LIVE report=inputs input=store file=~/soak-smoke-20261202-htWRO0/data/plant-0000000000000001.log status=ok records=24 bad=0 tail_bytes=0
LIVE report=run boot_id=50cc84be-79de-456c-b433-0b805bb12437 start_mono_ns=217717176373085 start_realtime_ns=1796273210997646830 stop=yes stop_mono_ns=217915409115731 stop_realtime_ns=1796273409230365205 stop_reason=signal duration_ns=198232742646 boot_changed=0 hub_boot=match capture_boot=match uninterrupted=yes
LIVE report=recorder samples=21 expected_samples=21 interval_ns=10000000000 max_spacing_ns=10000122204 spacing_gaps=0 late_lines=0 missed_samples=0 scan_error_samples=0 log_errors=0 log_truncations=0 recorder_errors=0 final_sample=yes
LIVE report=process role=hub present=19 missing=2 duplicate=0 zombie=0 stopped=0 unknown=0 restarts=0 instances=1 instances_not_listed=0 missing_periods=1 unreadable_proc_lines=0
LIVE report=instance role=hub pid=36291 start_ticks=21771666 first_mono_ns=217717176631574 last_mono_ns=217897176756838 samples=19 cpu_ms_first=0 cpu_ms_last=10 cpu_pct_x100_min=0 cpu_pct_x100_mean=0 cpu_pct_x100_max=9 cpu_pct_samples=18 rss_kb_first=1476 rss_kb_min=1476 rss_kb_max=1480 rss_kb_last=1480 hwm_kb_max=1480 fds_first=6 fds_max=8 fds_last=8 unreadable_values=0
LIVE report=missing_period role=hub from_mono_ns=217907176791828 to_mono_ns=open samples=2
LIVE report=process role=light present=18 missing=3 duplicate=0 zombie=0 stopped=0 unknown=0 restarts=1 instances=2 instances_not_listed=0 missing_periods=2 unreadable_proc_lines=0
LIVE report=instance role=light pid=36293 start_ticks=21771716 first_mono_ns=217717176631574 last_mono_ns=217787176755639 samples=8 cpu_ms_first=0 cpu_ms_last=0 cpu_pct_x100_min=0 cpu_pct_x100_mean=0 cpu_pct_x100_max=0 cpu_pct_samples=7 rss_kb_first=1400 rss_kb_min=1400 rss_kb_max=1468 rss_kb_last=1468 hwm_kb_max=1468 fds_first=4 fds_max=5 fds_last=5 unreadable_values=0
LIVE report=instance role=light pid=36302 start_ticks=21780419 first_mono_ns=217807176750308 last_mono_ns=217897176756838 samples=10 cpu_ms_first=0 cpu_ms_last=0 cpu_pct_x100_min=0 cpu_pct_x100_mean=0 cpu_pct_x100_max=0 cpu_pct_samples=9 rss_kb_first=1540 rss_kb_min=1540 rss_kb_max=1540 rss_kb_last=1540 hwm_kb_max=1540 fds_first=5 fds_max=5 fds_last=5 unreadable_values=0
LIVE report=missing_period role=light from_mono_ns=217797176751773 to_mono_ns=217807176750308 samples=1
LIVE report=missing_period role=light from_mono_ns=217907176791828 to_mono_ns=open samples=2
LIVE report=process role=soil present=19 missing=2 duplicate=0 zombie=0 stopped=0 unknown=0 restarts=0 instances=1 instances_not_listed=0 missing_periods=1 unreadable_proc_lines=0
LIVE report=instance role=soil pid=36294 start_ticks=21771716 first_mono_ns=217717176631574 last_mono_ns=217897176756838 samples=19 cpu_ms_first=0 cpu_ms_last=10 cpu_pct_x100_min=0 cpu_pct_x100_mean=0 cpu_pct_x100_max=9 cpu_pct_samples=18 rss_kb_first=1340 rss_kb_min=1340 rss_kb_max=1408 rss_kb_last=1408 hwm_kb_max=1408 fds_first=4 fds_max=5 fds_last=5 unreadable_values=0
LIVE report=missing_period role=soil from_mono_ns=217907176791828 to_mono_ns=open samples=2
LIVE report=process role=supervisor present=0 missing=0 duplicate=0 zombie=0 stopped=0 unknown=0 restarts=0 instances=0 instances_not_listed=0 missing_periods=0 unreadable_proc_lines=0
LIVE report=runs program=hub starts=1 exits=1 exit_nonzero=0 no_exit=0
LIVE report=exit program=hub mono_ns=217904388379252 status=0
LIVE report=runs program=light starts=2 exits=1 exit_not_stopped=0 no_exit=1
LIVE report=exit program=light mono_ns=217904380220638 result=STOPPED
LIVE report=runs program=soil starts=1 exits=1 exit_not_stopped=0 no_exit=0
LIVE report=exit program=soil mono_ns=217904207908755 result=STOPPED
LIVE report=storage files=1 records=24 bad=0 tail_bytes=0 sequence_breaks=0 start_records=1 light_records=19 soil_records=4 simulated_records=0
LIVE report=recovery events=1 not_ok=0 last_skipped_records=0 store_bad_records=0 skipped_match=yes removed_bytes_total=0
LIVE report=recovery_event mono_ns=217716672663362 result=OK valid_records=0 skipped_records=0 removed_bytes=0 next_sequence=1
LIVE report=readings sensor=light interval_ns=10000000000 planned=20 attempts=19 sample_lines=19 sample_seq_gaps=0 capture_runs=2 stored=19 stored_valid=19 stored_invalid=0 matched=19 mismatched=0 sampled_not_stored=0 lost=0 unknown=0 stored_without_sample=0 sample_no_time=0 stored_no_time=0 hub_drops=0 hub_accepted_lines=19 hub_rejected_lines=0
LIVE report=losses sensor=light detected_gaps=0 detected_missing=0 possible_capture_restarts=1 possible_hub_restarts=0 possible_gap_lines=1 time_gaps=1 time_gap_missing_estimate=1 unknown_start_ns=179659955 unknown_end_ns=11029252227
LIVE report=time_gap sensor=light from_mono_ns=217787355072725 to_mono_ns=217804380864052 gap_ns=17025791327 missing_estimate=1
LIVE report=readings sensor=soil interval_ns=60000000000 planned=4 attempts=4 sample_lines=4 sample_seq_gaps=0 capture_runs=1 stored=4 stored_valid=4 stored_invalid=0 matched=4 mismatched=0 sampled_not_stored=0 lost=0 unknown=0 stored_without_sample=0 sample_no_time=0 stored_no_time=0 hub_drops=0 hub_accepted_lines=4 hub_rejected_lines=0
LIVE report=losses sensor=soil detected_gaps=0 detected_missing=0 possible_capture_restarts=0 possible_hub_restarts=0 possible_gap_lines=0 time_gaps=0 time_gap_missing_estimate=0 unknown_start_ns=512764700 unknown_end_ns=18228808125
LIVE report=latency sensor=light status=ok measured=19 no_time=0 no_sync=0 min_ns=8515748 p50_ns=29015063742 p95_ns=59014087403 max_ns=59014087403 mean_ns=28412051812
LIVE report=latency sensor=soil status=ok measured=4 no_time=0 no_sync=0 min_ns=7208071646 p50_ns=58680982658 p95_ns=59006609812 max_ns=59006609812 mean_ns=45975498385
LIVE report=counts source=hub counters_valid=1 unexpected_resets=0 duplicate_samples=0 unlabeled_lines=0
LIVE report=counts source=light counters_valid=1 unexpected_resets=0 duplicate_samples=0 unlabeled_lines=0
LIVE report=counts source=soil counters_valid=1 unexpected_resets=0 duplicate_samples=0 unlabeled_lines=0
LIVE report=cross_check sensor=light hub_accepted_lines=19 stored=19 match=yes
LIVE report=cross_check sensor=soil hub_accepted_lines=4 stored=4 match=yes
LIVE report=finding code=process_missing role=hub samples=2
LIVE report=finding code=process_missing role=light samples=3
LIVE report=finding code=process_restart role=light count=1
LIVE report=finding code=process_missing role=soil samples=2
LIVE report=finding code=run_without_exit program=light count=1
LIVE report=finding code=time_gap sensor=light count=1 missing_estimate=1
LIVE report=summary findings=6
```

## Checked by hand

Every value below was worked out from the raw logs or from `storage-dump`, never from the report itself.

| Report value | Independent evidence | Agrees |
|---|---|---|
| `storage records=24 start_records=1 light_records=19 soil_records=4 bad=0 sequence_breaks=0` | `dump.txt` from #28: `records=24 start=1 light=19 soil=4 bad=0 sequence_breaks=0 result=PASS` | yes |
| `matched=19` light, `matched=4` soil, nothing lost or unknown | The 19 light and 4 soil `sample` lines in the capture logs, joined by hand to the dump's `mono_ns` and `source_sequence` | yes |
| `cross_check hub_accepted_lines=19/4 match=yes` | 23 `accepted` lines in `hub.log` (19 light, 4 soil) | yes |
| `capture_runs=2 possible_capture_restarts=1 possible_gap_lines=1`, `detected_gaps=0` | Two `hub_sink_open` lines in `light.log`; stored light source numbers go 1–8, then 1–11; one `possible_gap` line in `hub.log` (`previous_last_source_sequence=8 first_source_sequence=1`). The new run starts at 1, so no numbered reading is missing. | yes |
| `time_gap from 217787355072725 to 217804380864052 gap_ns=17025791327 missing_estimate=1` | Light seq 8 of the killed run and seq 1 of the new run; 17.03 s > 15 s; round(17.03 / 10) − 1 = 1 | yes |
| `planned=20` light, `planned=4` soil | Window 198.23 s (recorder start to stop). Light: 20 slots of 10 s start in it, and 19 stored + 1 estimated missing = 20. Soil: 4 slots of 60 s, and 4 attempts | yes |
| `unknown_start_ns=179659955 unknown_end_ns=11029252227` (light) | 217717356033040 − 217717176373085 and 217915409115731 − 217904379863504 | yes |
| Latency, light: `measured=19 min_ns=8515748 p50_ns=29015063742 p95_ns=59014087403 max_ns=59014087403 mean_ns=28412051812` | Computed in a separate Python script from the five `store_sync` lines and the 19 stored records (earliest covering sync at or after each record; nearest-rank percentiles) | yes, exactly |
| Latency, soil: `measured=4 min_ns=7208071646 p50_ns=58680982658 p95_ns=59006609812 max_ns=59006609812 mean_ns=45975498385` | The same script, 4 soil records | yes, exactly |
| `process role=light restarts=1 instances=2`, one missing period of 1 sample | #28 results: `missing role=light` at sample 9, `restart role=light` at sample 10, PIDs 36293 → 36302 | yes |
| Hub, light and soil each missing for 2 samples at the end (`to_mono_ns=open`) | #28 results: samples 20 and 21 after the stop show all three missing | yes |
| `runs program=light starts=2 exits=1 no_exit=1` | The killed run has no `exit` line (SIGKILL); the new run ends `result=STOPPED` | yes |
| `recorder samples=21 expected_samples=21 spacing_gaps=0 final_sample=yes` | #28 results: 21 samples, `late_wakeups=0`, the last one the final sample | yes |
| `counts ... counters_valid=1` for all three | #28 results: `valid=1` for the hub, light and soil counters | yes |
| `inputs input=recorder ... live=212 unknown_label=1` | The recorder's `start` line is `UNKNOWN` (written before any log was read); the other 212 lines are `LIVE` | yes |

**Bug found by this check:** the first run of the report said `planned=19` for light and `planned=3` for soil, one short. It divided the window by the interval and rounded down. Planned now counts the intervals that start in the window (rounded up), which still gives exactly 17,280 and 2,880 for 48 hours. See the agent review doc.

**Limits:** this run is about 3 minutes long and has one planned restart. It shows that the report reads the real formats and that its numbers agree with the other evidence. It is not a soak, and it measures no performance target. It had no hub restart, no recovery with skipped records, no reboot, and no lost readings, so those paths are covered only by the SIMULATED tests in `tests/test_soak_report.c`.
