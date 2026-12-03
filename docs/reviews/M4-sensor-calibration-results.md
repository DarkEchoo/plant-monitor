# M4 sensor checks: watering, air and reinsertion on the Raspberry Pi

| Item | Value |
|---|---|
| Date | 2026-12-03, 16:31–17:04 UTC (10:31–11:04 local, America/Chicago), Pi clock `NTPSynchronized=yes` |
| Who | Claude Code ran every program over SSH, at Michael's request. Michael handled the plant and the probe by hand. Claude Code did not observe the plant, the probe or the room. |
| Tree | `66f002f` on `michael/soak-report` (#29), copied with `git archive` into a new folder for each test. No code was changed. |
| Hardware | Raspberry Pi 3 Model B Plus Rev 1.4, aarch64; bus 1; BH1750 `0x23`; soil sensor `0x36`. No `sudo` was used. |
| Programs | `sensor-diag --bus 1 --light-addr 0x23 --soil-addr 0x36 --samples N`; for the stored runs, `plant-hub --data-dir data` with `plant-capture --sensor light` and `--sensor soil` on bus 1 with `--hub-socket data/hub.sock`, at the default proposed rates (light 10 s, soil 60 s) |
| Raw evidence | Kept on the Pi only, in the four folders listed under "Raw evidence". Not in this repository, and not changed or deleted. |

This is a summary written only from the saved `.out`, `.err`, `.exit` and `notes.txt` files. User names, the hostname and network details are left out on purpose. **What was done to the plant and probe comes from what Michael reported at the time.** It was not observed or measured by the programs.

All soil values are **raw capacitance counts** (`unit=raw_counts`). They are not percentages and are not calibrated. Light values are in millilux from the datasheet's *typical* factor (raw count ÷ 1.2 × 1000); they are shown here in lux.

## Results summary

| # | Test (as reported by Michael) | Folder | Readings | Validity | Soil (raw counts) | Light (lx) |
|---|---|---|---|---|---|---|
| 1 | Probe in the pot, about 30 min after a normal watering | `livesensors-3cvzfP` | diag 10 + 10; stored 25 light, 5 soil | all valid | diag mean 846.4; stored mean 857.6 | 331.7–339.2 |
| 2 | Water added directly to the soil around the probe, shortly before the run (exact time not recorded) | `soilwater-z8q17h` | 5 diag bursts of 20 + 20; stored 19 light, 4 soil | all valid | 100 diag readings: mean 850.5, SD 31.9 | 335.0–348.3 |
| 3 | Probe lifted out of the soil, hanging in air, touching nothing | `soilair-V85PIj` | diag 20 + 20 | all valid | **mean 322.5, SD 1.1** | 64.2–65.0 |
| 4 | Probe put back in the soil at the same depth as before | `soilback-X4nT50` | diag 20 + 20 | all valid | **mean 857.6, SD 29.2** | 531.7–540.0 |

Every check passed in all four tests:
- **Scans:** every scan showed only `0x23` and `0x36`.
- **`sensor-diag`:** every run printed `result=PASS failures=0`.
- **Readings:** every soil reading was `valid=1 unit=raw_counts stage=NONE rejected_value=none`, with no `RANGE` or `HW_ID` rejections.
- **Errors:** every `.err` file is empty.
- **Stored runs** (tests 1 and 2):
  - The hub and both captures exited 0 after SIGTERM, and no `plant-` process was left.
  - `storage-dump` gave `result=PASS` with 0 bad records and 0 sequence breaks.
  - Every record was `LIVE`, `simulated=0`, `clock_untrusted=0`, `time_unavailable=0`, `crc=OK`.
  - Every sample a capture logged was stored.
  - In test 1, the stored light readings were exactly 10.00 s apart.

## Soil readings in detail

| Condition | n | Min | Median | Max | Mean | SD |
|---|---|---|---|---|---|---|
| Earlier live runs, 2026-12-02 evening (stored, before today's watering) | 12 | 810 | 851.5 | 889 | 845.5 | 29.1 |
| Test 1: diag, about 30 min after watering | 10 | 817 | 835.5 | 898 | 846.4 | 26.9 |
| Test 1: stored | 5 | 823 | 857 | 893 | 857.6 | 25.3 |
| Test 2: burst 1 (16:45:46 UTC) | 20 | 810 | 843 | 909 | 847.5 | 28.5 |
| Test 2: burst 2 (16:46:50) | 20 | 795 | 848 | 907 | 853.1 | 33.7 |
| Test 2: burst 3 (16:47:54) | 20 | 803 | 845 | 910 | 848.9 | 32.5 |
| Test 2: burst 4 (16:48:59) | 20 | 807 | 852.5 | 912 | 851.2 | 31.2 |
| Test 2: burst 5 (16:50:03) | 20 | 802 | 851.5 | 909 | 852.1 | 33.1 |
| Test 2: all 5 bursts | 100 | 795 | 848 | 912 | 850.5 | 31.9 |
| Test 2: stored (16:50–16:53) | 4 | 831 | 860.5 | 908 | 865.0 | 31.5 |
| **Test 3: probe in air** | 20 | 320 | 322.5 | 324 | **322.5** | **1.1** |
| **Test 4: probe back in soil** | 20 | 824 | 848 | 918 | **857.6** | 29.2 |

The 2026-12-02 values come from the stored logs of three earlier live runs that are already on the Pi: `~/soak-smoke-20261202-htWRO0`, `~/plant-monitor-check.live-hub-NECs79` and `~/plant-monitor-check.recovery-final2-mPJctz`. They were read with `storage-dump` and not changed. Whether the plant had been watered before those runs is not recorded.

Within one `sensor-diag` run, consecutive soil readings are about 6 ms apart. The ±30-count spread is therefore present within a fraction of a second, not as a slow drift.

## What we learned

1. **The soil sensor responds to its surroundings.** In air it read 322.5 (SD 1.1); in the soil it reads about 850 (SD about 30). The gap of about 530 counts is about 17 times the soil spread.
2. **Reinsertion at the same depth reproduces the soil reading.**
   - Test 4's mean (857.6) is 7 counts from test 2's 100-reading mean (850.5).
   - A 20-reading mean is accurate to about ±7 counts (SD 29 ÷ √20 ≈ 6.5), so the difference is within noise.
   - The medians are identical (848).
3. **Watering did not change the reading measurably.**
   - The 100 readings taken right after water was added directly around the probe average 850.5.
   - That is the same as the readings before watering (845.5) and after the earlier watering (846.4 and 857.6).
   - The five bursts over about 4 minutes show no trend.
   - Any change from the water is under about 10 counts, much smaller than the single-reading spread.
   - **The data do not show why.** One possibility is that the soil was already wet enough that more water made little difference. Nothing measured here confirms that.
4. **Single soil readings are noisy in soil but not in air.** The SD is about 30 in soil and 1.1 in air. The spread therefore comes with the probe being in moist soil, not from the electronics or the I2C link. **Any decision should use a median of several readings, not one.**
5. **Light is steady when nobody handles the sensors.**
   - In tests 1 and 2 it held at about 332–348 lx within each run.
   - That matches the 2026-12-02 evening runs (335.0–354.2 lx, 55 stored readings).
   - Evening and morning giving about the same value suggests the sensor mostly sees artificial room light. That is an inference, not a measurement.
6. **Light changed a lot during the handling tests,** and the cause was not recorded.
   - It was about 64 lx (raw 77–78) while the probe hung in air, and about 536 lx (raw 638–648) right after reinsertion.
   - Shading by a person, a moved sensor (the two sensors share one cable path), or a change in room lighting would each explain it. None was observed.
   - **Whether the BH1750 is still in its earlier position should be checked by hand.**

## What is still uncalibrated

| Item | Status |
|---|---|
| Soil, air | **Measured: 322.5 counts (n = 20, SD 1.1).** Useful for spotting a probe pulled out of the soil, not as a moisture point. |
| Soil, moist (as found today) | **Measured: about 850 counts (n = 100, mean 850.5, SD 31.9), and reproducible after reinsertion.** Not proven to be "wet" or "saturated". |
| Soil, dry | **Not measured.** No reading of dry soil exists, so there is no basis for a "needs water" threshold. |
| Soil response to watering | **Not shown.** No measurable change from today's watering. |
| Soil firmware range | Unresolved (≤1023 on current firmware vs Adafruit's "about 200 to 2000"; see `docs/hardware-acceptance.md`). Today's values (320–918) fit either. |
| Light, absolute lux | Datasheet typical factor only (accuracy range 0.96–1.44, about ±20%). No reference meter. |
| Light, the plant's needs | No plant species or light requirement chosen yet. |
| Light, daylight vs lamp | Not measured. |
| Light, sensor position | Possibly disturbed during tests 3 and 4; to be checked by hand. |
| Clock with networking off | Not tested here; every record had `clock_untrusted=0`. |

## Physical tests still needed before thresholds are chosen

1. **Light sensor position.** Confirm the BH1750 is at leaf height, facing the same way as before, and fix it in place. Then take a burst and compare it with the 335–348 lx above under the same lighting.
2. **Dry-soil reference.** Leave the probe where it is and let the soil dry normally, with one burst a day (or let the 48-hour soak record it). Alternatively, take a separate burst in a cup of dry potting mix.
3. **Watering response.** At the next normal watering, once the soil is noticeably dry, take bursts just before and about 5, 30 and 120 minutes after, without touching the probe.
4. **Light ordering** (`docs/hardware-acceptance.md` step 6): covered, room and torch, room lights off and on, and one sunny midday reading, checking for saturation (`raw_count=65535`).
5. **Disconnect test** (`docs/hardware-acceptance.md` Part A, still not run): with the Pi powered off, unplug the soil cable, then confirm light keeps working and soil reports a failure.

## Raw evidence

Each folder is `~/plant-monitor-check.<name>` on the Pi. The evidence is in its `evid/` subfolder. The manifest hash below is `cd evid && find . -type f | sort | xargs sha256sum | sha256sum`, taken after the tests, so any later change to the evidence can be detected.

| Test | Folder | Files in `evid/` | Manifest SHA-256 |
|---|---|---|---|
| 1 | `livesensors-3cvzfP` | 17 | `04a0673ea2a973b1c614123d8c3978127964a3ba0e0b1d6f1bc688b43fac15d9` |
| 2 | `soilwater-z8q17h` | 29 | `df05c6252647020e7f2ee53f03a6da8012dd2d36c1ad05e99c6dc40d6e217ac4` |
| 3 | `soilair-V85PIj` | 6 | `f64b1fd24a140a0a0decdc186f50eaacbf6079bb71843c32811adee90d96e8fb` |
| 4 | `soilback-X4nT50` | 6 | `935c6d2a7f74f388595f828758d891123c0a39c9dc707ba6903172e07bac1fc7` |

## Deviations

- **One failed command before test 3.**
  - The first attempt combined a `git archive` pipe and a heredoc on one `ssh` command from the Mac's zsh. zsh fed both to the Pi's `bash`, which ran the archive's text as commands in the home folder.
  - What ran: `make` (it failed, because the home folder has no Makefile) and lines that failed with "command not found". The shell then stopped at a syntax error.
  - A search for every file changed under the home folder after 16:55 UTC found only the new, still empty `soilair-V85PIj` folder. No earlier evidence changed.
  - Test 3 was then copied, built and run in that same folder in separate steps.
- **The handling times were not recorded.** The exact time water was added for test 2 was not recorded, nor the probe's depth or position for any test.
- **Light was not controlled,** and the BH1750 may have been moved during tests 3 and 4 (see "What we learned", item 6).
- **No photos** were taken during these tests.
