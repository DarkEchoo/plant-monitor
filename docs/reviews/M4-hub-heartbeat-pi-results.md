# M4: hub heartbeats (--heartbeat-fd): Pi results

Date: 2026-12-03. Raspberry Pi 3 B+ (`plant-monitor`), kernel
`6.18.50-plantmonitor-va48`. No sensor or I2C bus was used in any of these
runs; every hub ran in SIMULATED mode with temporary folders.

## Normal checks (fresh folder)

Folder `~/plant-monitor-check.hubhb-final2-TUzoAP`, a copy of the tree
committed on `michael/hub-heartbeat`:

```
make (build) exit=0
make test exit=0
make asan exit=0
make memcheck exit=0
```

`SIMULATED hub process tests passed` appears in the test, asan and
memcheck output. Valgrind: 110 `ERROR SUMMARY: 0 errors` lines, none
nonzero.

An earlier full run in `~/plant-monitor-check.hubhb-final-ki1tj9` passed
build, test and asan but failed `make memcheck` (exit 2) on a wrong timing
assertion in `test_heartbeat_pipe`, with 0 Valgrind errors. The cause and
the corrected assertion are in M4-hub-heartbeat-agent-review.md.

## Under plant-supervisor (75 s)

Built in `~/plant-monitor-check.hubhb-dev-2U8wnS` from the same hub code
(before the review's test-only and doc fixes), run in
`~/plant-monitor-check.hubhb-sup-LPv5gr`:

```
plant-supervisor --run-dir RUN --simulated -- \
    hub:last:once:hb=hub build/plant-hub --data-dir DATA --simulated
```

SIGTERM to the supervisor after 75 s, past both the 60 s first-heartbeat
deadline and the 30 s hang window. Lines copied from the logs (long lines
cut):

```
supervisor exit=0
SIMULATED process=supervisor event=child_start mono_ns=304200627024842 name=hub pid=63940 attempt=1 heartbeat=hub first_heartbeat_due_ns=60000000000 due_mono_ns=304260627022238
SIMULATED process=supervisor event=heartbeat_first mono_ns=304200639343206 name=hub pid=63940 state=OK after_ns=13503513 next_due_mono_ns=304230639322685
SIMULATED process=supervisor event=child_term mono_ns=304275614834701 name=hub pid=63940 group=last
SIMULATED process=supervisor event=child_exit mono_ns=304275616308494 name=hub pid=63940 exit_status=0 runtime_ns=74990442916 end=stopped stop_requested=1 hb_valid=8 hb_malformed=0 hb_partial=0
heartbeat lines: 8
SIMULATED proc=hub event=heartbeat_fd mono_ns=304200627980721 fd=3 process=hub period_ns=10000000000
SIMULATED proc=hub event=stopping mono_ns=304275614912773 reason=signal
SIMULATED proc=hub event=exit mono_ns=304275615307198 status=0
```

- The supervisor got the first valid hub heartbeat 13.5 ms after the
  start (`after_ns=13503513`).
- 8 valid heartbeats received, 8 `heartbeat` lines in the hub's text
  log; no malformed or partial messages; no `child_hung` or `child_kill`.
- Clean stop: hub exit 0, supervisor exit 0.

Not measured here: `fdatasync` stall times on the microSD card (see
"Hub heartbeats and a slow disk" in docs/design.md).
