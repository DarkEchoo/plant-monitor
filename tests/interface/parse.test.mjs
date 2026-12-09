// parse.test.mjs: unit tests for the Cockpit page's pure functions.
// Run: node --test tests/interface/   (or `make interface-test`).
import test from "node:test";
import assert from "node:assert/strict";
import {
    labelBadge, bootMatches, readingFreshness, storageStage, sameReading,
    formatReading, formatAge, snapshotFreshness, processRows, filterLines,
    bootRelation, failedText, soilInterpretation, lightTotal, adviceFreshness,
    LIGHT_BANDS, LIGHT_SATURATED_MLX, lightBand, relativeMoisture,
    SOIL_BANDS, soilBand, unitObjectPath, displayedFreshness, formatWallNs, observeSeq, LOG_VIEW_MAX, SNAPSHOT_STALE_MS,
    exporterStatus, unitActiveState,
} from "../../interface/cockpit/plant-monitor/parse.js";

const BOOT = "3e976986-3435-4727-9f3b-84d7a7cb484c";
const S = 1e9;

test("labels are never guessed", () => {
    assert.equal(labelBadge("LIVE"), "LIVE");
    assert.equal(labelBadge("SIMULATED"), "SIMULATED");
    assert.equal(labelBadge("MIXED"), "MIXED");
    assert.equal(labelBadge(undefined), "UNKNOWN");
    assert.equal(labelBadge("live"), "UNKNOWN");
});

test("boot IDs must both be known and equal", () => {
    assert.equal(bootMatches(BOOT, BOOT), true);
    assert.equal(bootMatches(BOOT, "other"), false);
    assert.equal(bootMatches(BOOT, undefined), false);
    assert.equal(bootMatches("", ""), false);
});

test("freshness: current up to 2 intervals, stale after", () => {
    const sample = { mono_ns: 100 * S };
    assert.equal(readingFreshness(sample, 120 * S, 10 * S, true).state, "CURRENT");
    assert.equal(readingFreshness(sample, 120 * S + 1, 10 * S, true).state, "STALE");
    // the completed soak: the light sample from 19:51 seen 1.5 h later
    const r = readingFreshness({ mono_ns: 187536828000000 }, 187536828000000 + 5400 * S, 10 * S, true);
    assert.equal(r.state, "STALE");
    assert.equal(Math.round(r.ageS), 5400);
});

test("freshness: unknown without a reading, boot match or time", () => {
    assert.equal(readingFreshness(null, 1, 1, true).state, "UNKNOWN");
    assert.equal(readingFreshness({ mono_ns: 1 }, 2, 10, false).reason, "different or unknown boot");
    assert.equal(readingFreshness({ mono_ns: null }, 2, 10, true).state, "UNKNOWN");
    assert.equal(readingFreshness({ mono_ns: 5 }, 2, 10, true).state, "UNKNOWN"); // clock went back
});

test("storage stage: accepted is not stored until a sync covers it", () => {
    const acc = { sequence: 41, source_sequence: 7, mono_ns: 10 };
    assert.equal(storageStage(null, null), "none");
    assert.equal(storageStage(acc, null), "accepted");
    assert.equal(storageStage(acc, { last_sequence: 40 }), "accepted");
    assert.equal(storageStage(acc, { last_sequence: 41 }), "stored");
});

test("same reading needs the same source sequence, accepted after the sample", () => {
    const sample = { seq: 7, mono_ns: 10 };
    assert.equal(sameReading(sample, { source_sequence: 7, mono_ns: 11 }), true);
    assert.equal(sameReading(sample, { source_sequence: 6, mono_ns: 11 }), false);
    assert.equal(sameReading(sample, { source_sequence: 7, mono_ns: 9 }), false);
});

test("values keep their units", () => {
    assert.equal(formatReading({ value: 628333, unit: "millilux" }), "628.333 lux (628333 millilux)");
    assert.equal(formatReading({ value: 837, unit: "raw_counts" }), "837 raw_counts");
    assert.equal(formatReading(null), "none");
});

test("ages are readable and unknown stays unknown", () => {
    assert.equal(formatAge(5), "5 s");
    assert.equal(formatAge(125), "2 min 5 s");
    assert.equal(formatAge(5400), "1 h 30 min");
    assert.equal(formatAge(null), "unknown");
});

test("exporter freshness from the browser clock", () => {
    assert.equal(snapshotFreshness(1000, 1000 + SNAPSHOT_STALE_MS).state, "CURRENT");
    assert.equal(snapshotFreshness(1000, 1001 + SNAPSHOT_STALE_MS).state, "STALE");
    assert.equal(snapshotFreshness(null, 5).state, "UNKNOWN");
});

test("process rows: restarts, and 'stopped' after the supervisor exited", () => {
    const sup = {
        supervisor: { state: "exited", pid: 4789 },
        children: { light: { starts: 2, pid: 8519, state: "running", hangs: 0, degraded: 0,
                             exit: { signal: "9", end: "crashed" } } },
    };
    const rows = processRows(sup, {}, 0);
    const light = rows.find(r => r.name === "light");
    assert.equal(light.restarts, 1);
    assert.equal(light.state, "stopped");
    assert.equal(rows.find(r => r.name === "hub").restarts, null); // unknown, not 0
});

test("log filter: sources, event, order and the hard cap", () => {
    const logs = {
        hub: { recent: ["LIVE proc=hub event=heartbeat mono_ns=3", "LIVE proc=hub event=exit mono_ns=5"] },
        light: { recent: ["LIVE sensor=light event=sample mono_ns=4"] },
    };
    assert.deepEqual(filterLines(logs, ["hub", "light"], "", 10).map(l => l.mono), [3, 4, 5]);
    assert.deepEqual(filterLines(logs, ["hub"], "exit", 10).map(l => l.line), ["LIVE proc=hub event=exit mono_ns=5"]);
    const many = { hub: { recent: Array.from({ length: 5000 }, (_, i) => `x event=e mono_ns=${i}`) } };
    assert.equal(filterLines(many, ["hub"], "", 1e9).length, LOG_VIEW_MAX);
});

test("unit object path uses systemd's escaping", () => {
    assert.equal(unitObjectPath("plant-monitor@plantmonitor.service"),
        "/org/freedesktop/systemd1/unit/plant_2dmonitor_40plantmonitor_2eservice");
    assert.equal(unitObjectPath("1x.service"), "/org/freedesktop/systemd1/unit/_31x_2eservice");
});

test("a dead exporter never leaves a reading CURRENT", () => {
    const cur = { state: "CURRENT", ageS: 3, reason: null };
    const stale = { state: "STALE", ageS: 90, reason: null };
    const ok = { state: "CURRENT" }, dead = { state: "STALE" };
    assert.equal(displayedFreshness(cur, ok, null).state, "CURRENT");
    assert.equal(displayedFreshness(cur, dead, null).state, "UNKNOWN");
    assert.equal(displayedFreshness(cur, ok, "snapshot file not found").state, "UNKNOWN");
    assert.equal(displayedFreshness(cur, { state: "UNKNOWN" }, null).state, "UNKNOWN");
    assert.equal(displayedFreshness(stale, dead, null).state, "STALE");
    assert.equal(displayedFreshness(stale, dead, null).ageS, null);
});

test("wall times: valid, missing and absurd", () => {
    assert.equal(formatWallNs(1764891239000000000), "2025-12-04T23:33:59.000Z");
    assert.equal(formatWallNs(0), "no valid wall time");
    assert.equal(formatWallNs(1e30), "no valid wall time");
    assert.equal(formatWallNs("x"), "no valid wall time");
});

test("#41 review: a freshly opened page never trusts the first snapshot", () => {
    // A hung exporter left a snapshot whose readings were CURRENT when it froze.
    const t0 = 1_000_000;
    let seen = { firstReadMs: null, lastSeq: null, lastChangeMs: null };
    seen = observeSeq(seen, 41, t0);                       // first read after opening
    const cur = { state: "CURRENT", ageS: 3, reason: null };
    let snap = snapshotFreshness(seen.lastChangeMs, t0 + 1000, seen.firstReadMs);
    assert.equal(snap.state, "UNKNOWN");
    assert.equal(displayedFreshness(cur, snap, null).state, "UNKNOWN");
    seen = observeSeq(seen, 41, t0 + 10_000);              // same seq: no change
    snap = snapshotFreshness(seen.lastChangeMs, t0 + SNAPSHOT_STALE_MS + 1, seen.firstReadMs);
    assert.equal(snap.state, "STALE");
    assert.equal(displayedFreshness(cur, snap, null).state, "UNKNOWN");
});

test("#41 review: a live exporter becomes CURRENT once seq changes", () => {
    const t0 = 5_000;
    let seen = observeSeq({ firstReadMs: null, lastSeq: null, lastChangeMs: null }, 7, t0);
    seen = observeSeq(seen, 8, t0 + 5000);
    const snap = snapshotFreshness(seen.lastChangeMs, t0 + 6000, seen.firstReadMs);
    assert.equal(snap.state, "CURRENT");
    assert.equal(displayedFreshness({ state: "CURRENT", ageS: 3 }, snap, null).state, "CURRENT");
    assert.equal(snapshotFreshness(seen.lastChangeMs, t0 + 5001 + SNAPSHOT_STALE_MS, seen.firstReadMs).state, "STALE");
});

test("boot relation: same, earlier or unknown", () => {
    assert.equal(bootRelation(BOOT, BOOT), "same");
    assert.equal(bootRelation(BOOT, "other"), "earlier");
    assert.equal(bootRelation(BOOT, undefined), "unknown");
    assert.equal(bootRelation("", ""), "unknown");
});

test("freshness: a reading from an earlier boot is STALE, never current", () => {
    const r = readingFreshness({ mono_ns: 1 }, 2, 10, "earlier");
    assert.equal(r.state, "STALE");
    assert.equal(r.ageS, null);
    assert.equal(r.reason, "from an earlier boot");
    // still STALE (not UNKNOWN) when the exporter is not updating
    const shown = displayedFreshness(r, { state: "STALE" }, null);
    assert.equal(shown.state, "STALE");
    assert.equal(shown.reason, "from an earlier boot");
    // an unknown boot stays UNKNOWN
    assert.equal(readingFreshness({ mono_ns: 1 }, 2, 10, "unknown").state, "UNKNOWN");
});

test("readings keep raw values and units", () => {
    assert.equal(formatReading({ value: 644167, unit: "millilux", raw_count: 773 }),
        "644.167 lux (644167 millilux, raw 773)");
    assert.equal(formatReading({ value: 925, unit: "raw_counts", raw_count: 925 }),
        "925 raw_counts");
    assert.equal(formatReading({ value: null, unit: "raw_counts" }), "none");
});

test("a failed attempt shows its cause, never a value", () => {
    const t = failedText({ valid: false, value: null, i2c: "IO", errno: 121,
        stage: "READ", rejected_value: "none" });
    assert.equal(t, "no value: i2c IO, errno 121, stage READ");
    assert.equal(failedText({ valid: false, i2c: "OK", errno: 0, stage: "RANGE",
        rejected_value: "4000", unit: "raw_counts" }),
        "no value: i2c OK, stage RANGE, rejected value 4000 raw_counts (not used)");
    assert.equal(failedText(null), "none in this run");
});

test("soil interpretation only repeats the hub's analysis", () => {
    const advice = { soil: "AT_MOIST_REF", soil_median_counts: "881",
        soil_readings_used: "5", soil_air_ref_counts: "322",
        soil_moist_ref_counts: "850", soil_trend: "STABLE",
        soil_note: "Soil is at the moist reference, so no water is needed now." };
    const lines = soilInterpretation(advice);
    assert.deepEqual(lines, [
        "hub median of 5 readings: 881 raw counts → AT_MOIST_REF (trend STABLE)",
        "measured references: air 322, moist about 850 raw counts",
        "Soil is at the moist reference, so no water is needed now.",
    ]);
    for (const l of lines) assert.doesNotMatch(l, /%/);
    assert.deepEqual(soilInterpretation({ advice: "UNCALIBRATED" }), []);
    assert.deepEqual(soilInterpretation(null), []);
});

test("light total from the hub, in lux-hours", () => {
    assert.equal(lightTotal({ light_mlx_hours_24h: "5694097", light_coverage_pct_24h: "99",
        light: "TARGET_UNSET" }),
        "last 24 complete hours: 5694.1 lux-hours, 99% covered (TARGET_UNSET)");
    assert.equal(lightTotal({}), null);
});

test("soil interpretation ignores fields the hub wrote as none", () => {
    assert.deepEqual(soilInterpretation({ soil: "COLLECTING", soil_median_counts: "none",
        soil_readings_used: "0", soil_trend: "UNKNOWN", soil_air_ref_counts: "322",
        soil_moist_ref_counts: "850", soil_note: "Soil is collecting readings (3 in 10 min are needed)." }), [
        "hub soil state: COLLECTING",
        "measured references: air 322, moist about 850 raw counts",
        "Soil is collecting readings (3 in 10 min are needed).",
    ]);
    assert.equal(lightTotal({ light_mlx_hours_24h: "none" }), null);
});

test("advice freshness: same rules as readings, never current from a dead exporter", () => {
    const ok = { state: "CURRENT" }, dead = { state: "STALE" };
    const adv = { mono_ns: String(100 * S) };
    assert.equal(adviceFreshness(adv, "same", 150 * S, ok, null).state, "CURRENT");
    assert.equal(adviceFreshness(adv, "same", 221 * S, ok, null).state, "STALE");   // > 2 x 60 s
    assert.equal(adviceFreshness(adv, "same", 150 * S, dead, null).state, "UNKNOWN");
    assert.equal(adviceFreshness(adv, "same", 150 * S, ok, "read error").state, "UNKNOWN");
    assert.equal(adviceFreshness(adv, "earlier", 150 * S, dead, null).state, "STALE");
    assert.equal(adviceFreshness({ mono_ns: "none" }, "same", 150 * S, ok, null).state, "UNKNOWN");
});

test("light bands: decade edges from the cited reference table", () => {
    assert.deepEqual(LIGHT_BANDS.map(b => [b.label, b.minLux]),
        [["very dim", 0], ["dim", 10], ["moderate", 100], ["bright", 1000], ["very bright", 10000]]);
    const band = mlx => lightBand({ valid: true, unit: "millilux", value: mlx });
    assert.equal(band(0), "very dim");
    assert.equal(band(9999), "very dim");
    assert.equal(band(10000), "dim");            // 10 lx: lower edge belongs to the band
    assert.equal(band(99999), "dim");
    assert.equal(band(100000), "moderate");
    assert.equal(band(644167), "moderate");      // the soak's latest reading
    assert.equal(band(999999), "moderate");
    assert.equal(band(1000000), "bright");
    assert.equal(band(10000000), "very bright");
    assert.equal(band(LIGHT_SATURATED_MLX - 1), "very bright");
    assert.equal(band(LIGHT_SATURATED_MLX), "very bright (at the sensor's limit)");
    assert.equal(LIGHT_SATURATED_MLX, 54612500);   // include/analysis/plant_analysis.h
});

test("light band only for a valid light reading", () => {
    assert.equal(lightBand(null), null);
    assert.equal(lightBand({ valid: false, unit: "millilux", value: null }), null);
    assert.equal(lightBand({ valid: true, unit: "raw_counts", value: 500 }), null);
    assert.equal(lightBand({ valid: true, unit: "millilux", value: -1 }), null);
});

test("relative moisture: calibration needed unless the hub provides it", () => {
    const need = { text: "Calibration needed (no measured dry and wet soil references)", fromHub: false };
    assert.deepEqual(relativeMoisture(null), need);
    assert.deepEqual(relativeMoisture({ soil: "AT_MOIST_REF", soil_median_counts: "881",
        soil_air_ref_counts: "322", soil_moist_ref_counts: "850" }), need);   // never computed here
    assert.deepEqual(relativeMoisture({ soil_relative_moisture_pct: "none" }), need);
    for (const ok of ["0", "42", "100"])
        assert.deepEqual(relativeMoisture({ soil_relative_moisture_pct: ok }),
            { text: `${ok}% relative moisture (hub analysis; not volumetric water content)`, fromHub: true });
    for (const bad of ["101", "150", "007", "55.5", "-1", "abc"]) {
        const r = relativeMoisture({ soil_relative_moisture_pct: bad });
        assert.equal(r.fromHub, true, bad);   // shown with the advice's label and freshness
        assert.equal(r.text, `hub value unreadable (${bad})`);
    }
});

test("soil band: the hub's band beside its raw median, never computed here", () => {
    assert.deepEqual(SOIL_BANDS,
        ["VERY_DRY", "NEEDS_WATER", "GETTING_DRY", "HEALTHY_DAMP", "MOIST", "VERY_WET"]);
    const adv = (band, median, refs = "provisional") => ({ soil_moisture_band: band,
        soil_median_counts: median, soil_moisture_refs: refs });
    // the hub's own edges (tests/test_analysis.c, test_moisture_estimate):
    // the page repeats whatever band the hub chose, beside the median
    for (const [band, median] of [["VERY_DRY", "0"], ["VERY_DRY", "399"], ["NEEDS_WATER", "400"],
        ["NEEDS_WATER", "500"], ["GETTING_DRY", "501"], ["GETTING_DRY", "749"],
        ["HEALTHY_DAMP", "750"], ["HEALTHY_DAMP", "849"], ["MOIST", "850"], ["MOIST", "949"],
        ["VERY_WET", "950"], ["VERY_WET", "4095"]])
        assert.deepEqual(soilBand(adv(band, median)), { fromHub: true,
            text: `${band} (hub median ${median} raw counts; provisional reference band, not a calibration of this soil)` });
    // soil_moisture_refs is about the percentage's ends, not the band
    // limits: the band stays provisional whatever it says
    for (const refs of ["measured", null, "guessed"])
        assert.equal(soilBand(adv("MOIST", "881", refs)).text,
            "MOIST (hub median 881 raw counts; provisional reference band, not a calibration of this soil)",
            String(refs));
});

test("soil band: absent, none and invalid input", () => {
    assert.deepEqual(soilBand(null), { text: "no advice line yet", fromHub: false });
    assert.deepEqual(soilBand(undefined), { text: "no advice line yet", fromHub: false });
    // the Pi's v0.1.0 hub writes no band: never derived from the median here
    const old = { soil: "AT_MOIST_REF", soil_median_counts: "881",
        soil_air_ref_counts: "322", soil_moist_ref_counts: "850" };
    for (const b of [undefined, null, ""])
        assert.deepEqual(soilBand({ ...old, soil_moisture_band: b }),
            { text: "not reported by this hub version", fromHub: false });
    assert.deepEqual(soilBand({ soil_moisture_band: "none", soil_median_counts: "none" }),
        { text: "none yet (the hub has no soil median)", fromHub: true });
    // names the hub never writes, other spellings and markup are not guessed
    for (const bad of ["NONE", "UNKNOWN", "very_dry", "Moist", "DRY", " MOIST", "<b>WET</b>", "0"])
        assert.deepEqual(soilBand({ soil_moisture_band: bad, soil_median_counts: "881" }),
            { text: `hub value unreadable (${bad})`, fromHub: true }, bad);
    assert.equal(soilBand({ soil_moisture_band: "X".repeat(40) }).text,
        `hub value unreadable (${"X".repeat(16)})`);
    // a known band with a median the hub could not have written
    for (const m of ["none", "4096", "-1", "01", "12.5", "1e3", "", undefined, "99999"])
        assert.equal(soilBand({ soil_moisture_band: "MOIST", soil_median_counts: m,
            soil_moisture_refs: "provisional" }).text,
            `MOIST (hub median unreadable (${String(m).slice(0, 16)}); provisional reference band, not a calibration of this soil)`, String(m));
});

test("soil band: historical advice stays historical", () => {
    // the band comes from the advice line, so the page shows it with that
    // line's label and freshness (fromHub), and an earlier boot is STALE
    const adv = { label: "SIMULATED", mono_ns: String(100 * S), soil_moisture_band: "MOIST",
        soil_median_counts: "881", soil_moisture_refs: "provisional" };
    const ok = { state: "CURRENT" };
    assert.equal(soilBand(adv).fromHub, true);
    assert.equal(labelBadge(adv.label), "SIMULATED");
    assert.equal(adviceFreshness(adv, "earlier", 150 * S, ok, null).state, "STALE");
    assert.equal(adviceFreshness(adv, "same", 221 * S, ok, null).state, "STALE");
    assert.equal(adviceFreshness(adv, "same", 150 * S, ok, null).state, "CURRENT");
});

test("light band: non-integer and non-finite values", () => {
    const band = v => lightBand({ valid: true, unit: "millilux", value: v });
    assert.equal(band(9999.5), "very dim");
    assert.equal(band(NaN), null);
});

test("process rows: a supervisor log still being replayed never shows a live state", () => {
    // Partway through catch-up after an exporter restart: child_start and
    // heartbeat_first are read, the later child_exit lines are not yet.
    const sup = {
        supervisor: { state: "running", pid: 4789 },
        children: { hub: { starts: 1, state: "running" }, light: { starts: 2, state: "starting" },
                    soil: { starts: 1, state: "degraded" } },
    };
    const logs = { supervisor: { catching_up: true } };
    for (const unit of [true, false, null]) {
        const rows = processRows(sup, logs, 0, unit);
        for (const r of rows) {
            assert.equal(r.state, "catching up", `${r.name} with unit=${unit}`);
            assert.equal(r.kind, "unknown");
        }
        assert.equal(rows.find(r => r.name === "hub").logState, "running");
        assert.equal(rows.find(r => r.name === "light").logState, "starting");
    }
});

test("process rows: an inactive product unit overrides a live log state", () => {
    // Log fully read but ends without exit lines (e.g. a killed supervisor).
    const sup = { supervisor: { state: "running" },
                  children: { hub: { starts: 1, state: "running" }, light: { starts: 1, state: "hung" },
                              soil: { starts: 1, state: "exited" } } };
    const logs = { supervisor: { catching_up: false } };
    const off = processRows(sup, logs, 0, false);
    for (const name of ["supervisor", "hub", "light"]) {
        const r = off.find(x => x.name === name);
        assert.equal(r.state, "not running", name);
        assert.equal(r.kind, "stopped");
    }
    assert.equal(off.find(r => r.name === "hub").logState, "running");
    assert.equal(off.find(r => r.name === "soil").state, "exited");   // not a live state: kept
    // Unit active or unknown: the log state stands.
    assert.equal(processRows(sup, logs, 0, true).find(r => r.name === "hub").state, "running");
    assert.equal(processRows(sup, logs, 0, null).find(r => r.name === "hub").state, "running");
    assert.equal(processRows(sup, logs, 0).find(r => r.name === "hub").logState, null);
});

test("unit active state: only inactive or failed counts as not running", () => {
    assert.equal(unitActiveState({ active: "active" }), true);
    assert.equal(unitActiveState({ active: "inactive" }), false);
    assert.equal(unitActiveState({ active: "failed" }), false);
    assert.equal(unitActiveState({ active: "activating" }), null);
    assert.equal(unitActiveState(null), null);
    assert.equal(unitActiveState(undefined), null);
});

test("exporter status: a missing snapshot file says the exporter is not running", () => {
    const unknown = snapshotFreshness(undefined, 1000, 0);
    // Page opened (or reloaded) while the exporter is stopped: no snapshot at all.
    const none = exporterStatus(false, unknown, "snapshot file not found", true);
    assert.equal(none.badge.text, "EXPORTER NOT RUNNING");
    assert.match(none.banner, /not running/);
    assert.match(none.banner, /Nothing on this page is current/);
    assert.doesNotMatch(none.banner, /below/);
    // Stopped while the page was open: the last snapshot is still shown.
    const fresh = snapshotFreshness(0, 1000, 0);
    const kept = exporterStatus(true, fresh, "snapshot file not found", true);
    assert.equal(kept.badge.text, "EXPORTER NOT RUNNING");
    assert.match(kept.banner, /last snapshot/);
    assert.match(kept.banner, /STALE or UNKNOWN/);
    // The missing file never reads as "checking".
    for (const st of [none, kept]) assert.doesNotMatch(st.badge.text + st.banner, /CHECKING|Checking/);
});

test("exporter status: other read errors, stale, checking and current", () => {
    const err = exporterStatus(true, snapshotFreshness(0, 1000, 0), "permission denied", false);
    assert.equal(err.badge.text, "EXPORTER UNREADABLE");
    assert.match(err.banner, /permission denied/);
    const stale = exporterStatus(true, snapshotFreshness(0, SNAPSHOT_STALE_MS + 1, 0), null, false);
    assert.equal(stale.badge.text, "EXPORTER STALE");
    assert.match(stale.banner, /not updating/);
    const checking = exporterStatus(true, snapshotFreshness(undefined, 1000, 0), null, false);
    assert.equal(checking.badge.text, "CHECKING EXPORTER");
    assert.match(checking.banner, /Checking/);
    const loading = exporterStatus(false, snapshotFreshness(undefined, 0, null), null, false);
    assert.equal(loading.banner, null);
    const current = exporterStatus(true, snapshotFreshness(500, 1000, 0), null, false);
    assert.equal(current.badge, null);
    assert.equal(current.banner, null);
});

test("process rows: no live state while the exporter is not current", () => {
    // Exporter stopped or stale, product unit still active: the old snapshot's
    // "running" is not evidence of current liveness.
    const sup = { supervisor: { state: "running" },
                  children: { hub: { starts: 1, state: "running" }, light: { starts: 1, state: "degraded" },
                              soil: { starts: 1, state: "exited" } } };
    const logs = { supervisor: { catching_up: false } };
    const rows = processRows(sup, logs, 0, true, false);
    for (const name of ["supervisor", "hub", "light"]) {
        const r = rows.find(x => x.name === name);
        assert.equal(r.state, "unknown", name);
        assert.equal(r.kind, "unknown");
    }
    assert.equal(rows.find(r => r.name === "light").logState, "degraded");
    assert.equal(rows.find(r => r.name === "soil").state, "exited");
    // An inactive unit still says "not running" when the exporter is down.
    assert.equal(processRows(sup, logs, 0, false, false).find(r => r.name === "hub").state, "not running");
    assert.equal(processRows(sup, logs, 0, true, true).find(r => r.name === "hub").state, "running");
});

test("process rows: the replayed state is the log's, not the page's 'stopped'", () => {
    const sup = { supervisor: { state: "exited" }, children: { hub: { starts: 1, state: "running" } } };
    const r = processRows(sup, { supervisor: { catching_up: true } }, 0, null, true).find(x => x.name === "hub");
    assert.equal(r.state, "catching up");
    assert.equal(r.logState, "running");
});

test("unit active state: a unit waiting to restart after a crash is not running", () => {
    assert.equal(unitActiveState({ active: "activating", sub: "auto-restart" }), false);
    assert.equal(unitActiveState({ active: "activating", sub: "start" }), null);
});
