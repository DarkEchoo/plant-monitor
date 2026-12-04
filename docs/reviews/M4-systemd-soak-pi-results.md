# M4: systemd unit ready for the 48-hour soak: Pi results

Date: 2026-12-04. Raspberry Pi 3 B+ (`plant-monitor`), kernel
`6.18.50-plantmonitor-va48`, systemd 257 (`257.13-1~deb13u1`). No sensor
or I2C bus was used. The service was **not** installed, enabled or
started, the Pi was not rebooted, and `/var/lib/plant-monitor` did not
exist (`ls -ld`: "No such file or directory").

## Unit check

A copy of `deploy/systemd/plant-monitor@.service`, named
`plant-monitor@plantmonitor.service`, in the check folder (no install, no
sudo):

```
$ systemd-analyze verify ./plant-monitor@plantmonitor.service
systemd-analyze verify exit=0
```

No messages. Limit: `ExecStart=` runs `/bin/sh`, so verify does not check
the program paths inside the `sh -c` line. At the time of this check, the
Pi's `~/plant-monitor/build` (built Oct 28) had `plant-capture` but no
`plant-supervisor` or `plant-hub`, so the service could not start yet. It
was not changed. See "Before installing" in `deploy/systemd/README.md`.

## Normal checks (fresh folder)

Folder `~/plant-monitor-check.systemd-final-SaumN0`, a `git archive` of
the working tree of `michael/systemd-soak` (tree
`df68a68df7b82a485a36429edbaaf8e58e0265c8`, equal to the commit
apart from this file and `M4-systemd-soak-agent-review.md`).
Started 2026-12-04T13:13:22-06:00, ended 13:21:38.

```
make (build) exit=0
make test exit=0
make asan exit=0
make memcheck exit=0
```

- `supervisor policy tests passed` and `supervisor process tests passed`
  in the test output; `SIMULATED hub process tests passed` appears in the
  test, asan and memcheck output.
- asan: no AddressSanitizer, LeakSanitizer or UBSan report. The only
  matching line is the test's own count, "ASan build: reaped 3
  LeakSanitizer tracer stray(s)" (test-only, see "LeakSanitizer tracer
  strays" in `M4-supervisor-core-agent-review.md`).
- Valgrind: 110 `ERROR SUMMARY` lines, all `0 errors from 0 contexts`.
- The built `plant-supervisor --help` prints:

  ```
  The systemd unit gives every child a heartbeat, e.g.:
    -- hub:last:hb=hub /path/to/plant-hub ...
    -- light:hb=light /path/to/plant-capture --sensor light ...
    -- soil:hb=soil /path/to/plant-capture --sensor soil ...
  ```

An earlier run of the same code before the review's comment and README
fixes (`~/plant-monitor-check.systemd-BygwYa`, started
2026-12-04T12:59:00-06:00) also gave exit 0 for all four, and
`systemd-analyze verify` exit 0 with no messages.

## Not tested here

Pi tests 2–4 in `deploy/systemd/README.md` (real programs under the
supervisor, heartbeats with real sensors, the installed service, reboot)
are still pending, and must pass before the soak.
