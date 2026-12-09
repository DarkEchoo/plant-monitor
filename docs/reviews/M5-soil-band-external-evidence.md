# M5: external evidence for the soil bands, and why the page said "Calibration needed"

| Item | Value |
|---|---|
| Date | 2026-12-09 |
| Who | Claude Code researched this at Jesse's request. Nothing was measured, and the Pi was not touched. |
| Tree | `main` at `467b63f` |
| Question | Do published measurements of the same Adafruit STEMMA soil sensor (seesaw firmware) support the hub's descriptive soil bands? |

## 1. Why the deployed page says "Calibration needed"

There are three causes, and none is a bug:

1. **The Pi runs an older hub.** The Pi product is `v0.1.0`, and its advice line has no band fields at all. The bands came in #44 and the dry threshold in #49, and neither has been deployed. Until a separate deployment step, no page change can show a band on the Pi. (Sources: `deploy/cockpit/README.md`; `docs/reviews/M5-cockpit-dashboard-agent-review.md`, round 18.)
2. **The page never read the band.**
   - `relativeMoisture` in `interface/cockpit/plant-monitor/parse.js` reads only `soil_relative_moisture_pct`. That field is reserved for measured calibration, and no hub writes it.
   - So "Calibration needed" is the correct output for every current hub.
   - The hub writes the band as `soil_moisture_band`. Displaying it was deferred to a follow-up PR (Jesse's decision on #41, 2026-12-09), and that PR was never opened. This branch is that follow-up.
3. **One help line was outdated on `main`.** It said "there is no dry threshold, no watering trigger". That is true for `v0.1.0` but not for `main`, where #49 added the 500-count threshold and WATER advice.

## 2. Sources

"Read" means we read the source directly. "Snippet" means we saw only a search-engine summary because the page did not load from here, so its numbers are **not used** below.

| # | Source | Status | What it says (raw counts) | Conditions given |
|---|---|---|---|---|
| A | Adafruit product page 4026, <https://www.adafruit.com/product/4026> | read | "ranging from about 200 (very dry) to 2000 (very wet)"; firmware "tweaked … to take more oversamples" (2020-01-07) | none |
| B | Our firmware review, `docs/reviews/M2-step4-soil.md` | read (repo) | In the firmware source as reviewed (commit `20e2892`), the soil board uses `OVERSAMPLE_64`, so the arithmetic maximum is 65535 / 64 = **1023**. `OVERSAMPLE_64` arrived in `3a39cd0` (2019-12-15); before it, `OVERSAMPLE_4` gave a bound of 16383. The Arduino `touchRead` is documented as 0–1023. | A source bound, not a measurement. Our board's firmware version is unknown. |
| C | Adafruit_Seesaw issue #22 (2019-03-25), <https://github.com/adafruit/Adafruit_Seesaw/issues/22> | read | ladyada: VWC is "totally not possible. its only a capacitive measurement"; calibrating "against a known source … totally 100% not guaranteed" | n/a |
| D | Adafruit_Blinka issue #84 (2019-02), <https://github.com/adafruit/Adafruit_Blinka/issues/84> | read | "pot of wet dirt": about 732–788 on a Pi, about 614 on a Metro M4; thumb on the sensor: max 1015 | Older firmware; no soil type or depth given |
| E | Adafruit_CircuitPython_seesaw PR #24 (2019-02-22), <https://github.com/adafruit/Adafruit_CircuitPython_seesaw/pull/24> | read | Three reads: 359, 1015, 362 | Conditions not stated |
| F | Adafruit_Seesaw issue #37 (2021-04), <https://github.com/adafruit/Adafruit_Seesaw/issues/37> | read | "200-1200" and "300 to 1100" with working library versions; ladyada: "no units" | Air, soil or water not stated |
| G | MatterOfMoisture, <https://github.com/wundabar0/MatterOfMoisture> | read | `CAPREAD_MIN = 345` "Dry (air)"; `CAPREAD_MAX = 1016` "Wet (fully submerged)"; labelled "Example Calibration Values" | Air and plain water, **not soil** |
| H | K. Aguilar, MSEE thesis, University of Washington, 2025, <https://digital.lib.washington.edu/server/api/core/bitstreams/e21f230c-462d-4065-b2f8-def60ef07e14/content> | read (text extracted) | No raw counts. Readings "failed to align with the observable" drying, "lacked the resolution to capture subtle but important transitions"; gravimetric conversion to VWC "was not successful" | Same sensor model, in soil |
| I | Adafruit forums (t=146478, 149521, 157971, 174914, 198933) and the Learn guide pages | snippet only | Air about 316–350; a ceiling at 1015–1017 in water or wet soil; "dry" soil reported as about 400 by one user and 700–800 by another; the guide is quoted as "about 300 to 500" in soil, depending on packing | Not verified; **not used** |
| — | Our own measurements, `docs/reviews/M4-sensor-calibration-results.md` | measured | Air 322.5 (n = 20, SD 1.1); moist soil about 850 (n = 100, SD 31.9), reproduced after reinsertion | Our potting mix and depth |

No peer-reviewed or otherwise reproducible study was found that reports raw counts for this sensor in soil of known water content.

## 3. Assessment of each band edge

| Hub band (raw counts) | External support | Verdict |
|---|---|---|
| `NEAR_AIR` ≤ 352 (separate soil state) | Two stated air readings agree: 322.5 (ours) and 345 (G). E's 359 and 362 are similar, but their conditions are not stated. | **Supported as a probe-in-air check, not as a soil label.** Air readings differ by about 20–40 counts between reports, so the 30-count margin is right for our board but should not be copied to another. |
| `VERY_DRY` < 400 | Nothing measures dry *soil* in this range. Air alone lands here. | Not supported as a soil-moisture point. |
| `NEEDS_WATER` 400–500 | None. The only dry-soil reports are snippets that contradict each other (about 400 vs 700–800). | **Not supported.** |
| `GETTING_DRY` 501–749 | None. | Not supported. |
| `HEALTHY_DAMP` 750–849 | D: 732–788 in "wet dirt" with one host and about 614 with another in the same report (whether the sensor and pot were the same is not stated). | Not supported. The same "wet" description crosses two of our bands. |
| `MOIST` 850–949 | Ours: the edge sits at our moist reference (mean 850.5). But the median of our 100 freshly watered readings was 848, and so was the reinsertion median: our own watered pot reads **on the `HEALTHY_DAMP`/`MOIST` edge**. M4 also says 850 is not proven to be wet or saturated. | **Not supported as a band**, only as a reference point for our pot. |
| `VERY_WET` ≥ 950 | D, E: about 1015 for a thumb or one unexplained read, on the older `OVERSAMPLE_4` firmware (bound 16383, so 1015 was not a firmware limit there). G: 1016 in plain water, firmware unknown. B: 1023 is an arithmetic bound in the firmware source from `3a39cd0` on. | **Not established.** The measured values of about 1015 are on older or unknown firmware, and the 1023 bound is arithmetic. Neither shows where wet *soil* reads on our board. A reading near the top means "near the sensor's limit", not "waterlogged", and H suggests the sensor can stop resolving changes before soil is very wet. |

### Why the sources disagree

- **Firmware.**
  - The manufacturer's 200–2000 range cannot occur on firmware from `3a39cd0` on, which caps at 1023 (B).
  - The 2019 reports (D, E) predate that commit.
  - Our board's firmware version is unknown, so we cannot tell which scale our counts are on, only that they stay under 1023.
- **Soil and packing.** The reading is a capacitance between one plate and everything near it. The quoted Adafruit guidance (I, unverified) and ladyada (C) both say the value depends on the medium and how tightly it is packed. A count from one mix does not transfer to another.
- **Probe placement.** The same Blinka thread (D) shows two "wet dirt" setups about 120–170 counts apart. Depth, contact with the pot wall and air gaps around the plate all change the reading. Our own spread in soil (SD about 30) is about 30 times our spread in air.
- **Air and water are not soil.** The best-documented external pair (G: 345/1016) is air and plain water. Those values describe the sensor's span, not "dry soil" and "wet soil".

## 4. Conclusion

- **No defensible external thresholds exist for dry, damp, moist or wet soil on this sensor.** Published data support only two anchors, and only loosely:
  - a probe-in-air reading of about 320–360;
  - a high end: an arithmetic bound of 1023 in the firmware source from `3a39cd0` on, and readings of about 1015–1016 in water or under a thumb on older or unknown firmware.
- **Neither anchor is a soil-moisture level.** The interior edges (400, 500, 750, 850, 950) are neither confirmed nor contradicted by reproducible measurements.
- **The hub's thresholds are therefore not changed on this branch.**
  - They stay what `docs/design.md` already calls them: team-chosen, provisional reference bands that are not a calibration of our soil.
  - A band alone is not proof that the plant needs water; only the hub's WATER advice code is a watering instruction.
- The earlier wording "published readings of the same sensor", used for the 500-count dry threshold (#49), named no source. This review found no published soil measurement that supports 500 specifically. `docs/design.md` now says so.
- **What would make the bands defensible** is the dry and wet reference procedure already set out in `deploy/cockpit/README.md`: our mix, our depth, our board. No literature search can replace it.

## 5. Changes on this branch

**The page (display only).**
- It now shows the hub's own `soil_moisture_band` beside the hub's raw median, **always** labelled "provisional reference band, not a calibration of this soil". It ignores `soil_moisture_refs` for this label, because that field describes only the percentage estimate's ends, not the band limits (fresh-context review, finding 1).
- The band shows in the soil row and in the hub-analysis notes, so it is still visible when the latest soil capture failed (review finding 5).
- The band carries the advice line's data label (LIVE/SIMULATED) and freshness (CURRENT/STALE/UNKNOWN; STALE from an earlier boot), like the advice text.
- The page never derives a band from counts.
- A hub that writes no band (`v0.1.0`) shows "not reported by this hub version", and the page still shows "Calibration needed" for the percentage, which stays true.

**The soil help text** is now right for both hub versions.

**The hub, exporter and thresholds** are not changed. Nothing is deployed.

**The Pi cannot show a band yet.** Its `v0.1.0` hub's advice line has no `soil_moisture_band` field, so the page there will say "not reported by this hub version" even after this page is installed. A band appears only once main's hub (#44, #49) is deployed, which is a separate step that this branch does not take.

**Tests.**
- Page: every hub band edge, passed through unchanged. Also: an absent band, `none`, unknown or differently spelled names, markup, over-long values, impossible medians (`4096`, `-1`, `01`, `12.5`, `1e3`, `none`, empty), and historical (STALE, SIMULATED) advice.
- Exporter: a SIMULATED advice line with a band keeps its fields, label and time, and is dropped when the hub restarts.
- The hub's own band edges are already tested in `tests/test_analysis.c` (`test_moisture_estimate`, at counts including 0, 299, 300, 399, 400, 500, 501, 749, 750, 849, 850, 949, 950, 1000 and 4095), and so is its rejection of out-of-range readings.

**Flagged for Michael (analysis owner; not changed here).** Some of the hub's band names and notes imply recommendations or judgements that no measurement establishes:
- `NEEDS_WATER` and its note "Estimate: needs water (approximate)." read as a watering instruction. Only the WATER advice code may be one, and the 400–500 edges are unmeasured.
- `HEALTHY_DAMP` and its note "Estimate: healthy and damp." judge the plant's health. Nothing measured shows that 750–849 counts is healthy for this plant. Our own freshly watered pot reads at 848, on this band's upper edge.
- `VERY_WET`'s note says "check the soil", which is milder, but its edge (950) is also unmeasured.

Renaming them to purely descriptive, provisional labels (for example `DRY`, `DAMP`, `MOIST` and `WET`) and rewording the notes changes `src/analysis/` and the advice-line vocabulary, so it is his decision. The page shows the hub's band names unchanged, always with "provisional reference band, not a calibration of this soil". It does not show the hub's `soil_moisture_note` text.
