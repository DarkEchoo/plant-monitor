/*
 * parse.js: pure functions for the plant-monitor Cockpit page. No DOM and
 * no cockpit API here, so every rule is unit-tested with `node --test`.
 * The page is read-only; nothing here writes, spawns or signals.
 */

/* Freshness limits. A reading is stale when older than STALE_FACTOR
 * sample intervals; the snapshot itself is stale after SNAPSHOT_STALE_MS. */
export const STALE_FACTOR = 2;
export const SNAPSHOT_STALE_MS = 15000;
export const LOG_VIEW_MAX = 1000;

/* labelBadge: the data label of a snapshot or line, never guessed. */
export function labelBadge(label) {
    if (label === "LIVE" || label === "SIMULATED" || label === "MIXED")
        return label;
    return "UNKNOWN";
}

/* bootMatches: both IDs known and equal (ages are comparable only then). */
export function bootMatches(snapshotBootId, logBootId) {
    return typeof snapshotBootId === "string" && snapshotBootId.length > 0 &&
        snapshotBootId === logBootId;
}

/*
 * bootRelation: "same" when both boot IDs are known and equal, "earlier"
 * when both are known and differ (a log can only come from this boot or an
 * earlier one), else "unknown".
 */
export function bootRelation(snapshotBootId, logBootId) {
    if (bootMatches(snapshotBootId, logBootId)) return "same";
    if (typeof snapshotBootId === "string" && snapshotBootId.length > 0 &&
        typeof logBootId === "string" && logBootId.length > 0)
        return "earlier";
    return "unknown";
}

/* ageNs: now minus then on CLOCK_MONOTONIC, or null if not comparable. */
export function ageNs(nowMonoNs, thenMonoNs) {
    if (typeof nowMonoNs !== "number" || typeof thenMonoNs !== "number")
        return null;
    if (thenMonoNs > nowMonoNs)
        return null;
    return nowMonoNs - thenMonoNs;
}

/*
 * readingFreshness: CURRENT, STALE or UNKNOWN for a capture's latest
 * sample, with the reason. Age uses mono_ns only (the Pi's wall clock is
 * untrusted without a network), and only within the same boot. `boot` is
 * true or "same", "earlier" (STALE: a reading from an earlier boot can
 * never be current; its age is not comparable), or false / "unknown".
 */
export function readingFreshness(sample, nowMonoNs, intervalNs, boot) {
    if (!sample)
        return { state: "UNKNOWN", ageS: null, reason: "no reading" };
    if (boot === "earlier")
        return { state: "STALE", ageS: null, reason: "from an earlier boot" };
    if (boot !== true && boot !== "same")
        return { state: "UNKNOWN", ageS: null, reason: "different or unknown boot" };
    const age = ageNs(nowMonoNs, sample.mono_ns);
    if (age === null)
        return { state: "UNKNOWN", ageS: null, reason: "no usable time" };
    const ageS = age / 1e9;
    if (typeof intervalNs !== "number" || intervalNs <= 0)
        return { state: "UNKNOWN", ageS, reason: "unknown interval" };
    if (age > STALE_FACTOR * intervalNs)
        return { state: "STALE", ageS, reason: `older than ${STALE_FACTOR}× ${intervalNs / 1e9} s` };
    return { state: "CURRENT", ageS, reason: "" };
}

/*
 * storageStage: how far the hub's latest accepted reading for a sensor
 * got. "accepted" means it arrived through the socket and was parsed;
 * "stored" means a later store_sync (after fdatasync) covers its sequence.
 */
export function storageStage(accepted, storeSync) {
    if (!accepted || typeof accepted.sequence !== "number")
        return "none";
    if (storeSync && typeof storeSync.last_sequence === "number" &&
        accepted.sequence <= storeSync.last_sequence)
        return "stored";
    return "accepted";
}

/*
 * sameReading: the hub's latest accepted record is the capture's latest
 * sample (same source sequence, accepted at or after the sample's time).
 */
export function sameReading(sample, accepted) {
    return !!sample && !!accepted &&
        typeof sample.seq === "number" &&
        sample.seq === accepted.source_sequence &&
        typeof sample.mono_ns === "number" &&
        typeof accepted.mono_ns === "number" &&
        accepted.mono_ns >= sample.mono_ns;
}

/*
 * formatReading: a value with its unit; millilux is also shown as lux
 * (the capture's datasheet-typical conversion, raw count / 1.2), with the
 * stored millilux and the sensor's raw count kept visible.
 */
export function formatReading(sample) {
    if (!sample || typeof sample.value !== "number")
        return "none";
    if (sample.unit === "millilux") {
        const raw = typeof sample.raw_count === "number" ? `, raw ${sample.raw_count}` : "";
        return `${(sample.value / 1000).toFixed(3)} lux (${sample.value} millilux${raw})`;
    }
    return `${sample.value} ${sample.unit || "(no unit)"}`;
}

/*
 * failedText: why an attempt failed (never a usable value), or a note if
 * none. A value the capture rejected (e.g. out of range) is shown with its
 * unit and marked as rejected, not used.
 */
export function failedText(sample) {
    if (!sample) return "none in this run";
    const parts = [`i2c ${sample.i2c ?? "unknown"}`];
    if (sample.errno) parts.push(`errno ${sample.errno}`);
    if (sample.stage) parts.push(`stage ${sample.stage}`);
    if (sample.rejected_value && sample.rejected_value !== "none")
        parts.push(`rejected value ${sample.rejected_value} ${sample.unit || "(no unit)"} (not used)`);
    return `no value: ${parts.join(", ")}`;
}

/* present: an advice field that holds a value (the hub writes "none"). */
function present(v) {
    return v !== undefined && v !== null && v !== "" && v !== "none";
}

/* HUB_ADVICE_PERIOD_NS: the hub writes advice every 60 s (include/hub/hub.h). */
export const HUB_ADVICE_PERIOD_NS = 60e9;

/*
 * adviceFreshness: the hub advice line's freshness, by the same rules as a
 * reading: STALE after STALE_FACTOR advice periods or from an earlier boot,
 * and never CURRENT unless the snapshot itself is CURRENT.
 */
export function adviceFreshness(advice, boot, nowMonoNs, snapshotFresh, readError) {
    const sample = advice && present(advice.mono_ns) ? { mono_ns: Number(advice.mono_ns) } : null;
    return displayedFreshness(
        readingFreshness(sample, nowMonoNs, HUB_ADVICE_PERIOD_NS, boot),
        snapshotFresh, readError);
}

/*
 * soilInterpretation: the hub's own soil analysis from its advice line,
 * repeated as text. Nothing is computed here: no percentage, no threshold.
 */
export function soilInterpretation(advice) {
    if (!advice || !advice.soil) return [];
    const lines = [];
    if (present(advice.soil_median_counts))
        lines.push(`hub median of ${present(advice.soil_readings_used) ? advice.soil_readings_used : "?"} readings: ` +
            `${advice.soil_median_counts} raw counts → ${advice.soil}` +
            (present(advice.soil_trend) ? ` (trend ${advice.soil_trend})` : ""));
    else
        lines.push(`hub soil state: ${advice.soil}`);
    if (present(advice.soil_air_ref_counts) && present(advice.soil_moist_ref_counts))
        lines.push(`measured references: air ${advice.soil_air_ref_counts}, ` +
            `moist about ${advice.soil_moist_ref_counts} raw counts`);
    if (present(advice.soil_note)) lines.push(advice.soil_note);
    return lines;
}

/*
 * LIGHT_BANDS: descriptive illumination bands, one per factor of ten,
 * from the reference illuminance table in Wikipedia's "Lux" article
 * (citing Schlyter, NOAO, OSHA 1926.56 and EN 12464): civil twilight
 * 3.4 lx; living room 50, hallway 80; very dark overcast day 100, office
 * 320-500; overcast day 1,000; full daylight 10,000-25,000, direct sun
 * 32,000+. They describe illumination only, not whether a plant gets
 * enough light. Edit this table (and deploy/cockpit/README.md) to change
 * them; each band runs from minLux up to the next band's minLux.
 */
export const LIGHT_BANDS = Object.freeze([
    Object.freeze({ minLux: 0, label: "very dim" }),
    Object.freeze({ minLux: 10, label: "dim" }),
    Object.freeze({ minLux: 100, label: "moderate" }),
    Object.freeze({ minLux: 1000, label: "bright" }),
    Object.freeze({ minLux: 10000, label: "very bright" }),
]);

/* LIGHT_SATURATED_MLX: the driver's largest value, raw count 65535
 * (PLANT_LIGHT_SATURATED_MLX in include/analysis/plant_analysis.h). */
export const LIGHT_SATURATED_MLX = 54612500;

/* lightBand: the band label of a valid millilux reading, or null. */
export function lightBand(sample) {
    if (!sample || !sample.valid || sample.unit !== "millilux" ||
        typeof sample.value !== "number" || sample.value < 0)
        return null;
    if (sample.value >= LIGHT_SATURATED_MLX) return "very bright (at the sensor's limit)";
    let label = null;
    for (const b of LIGHT_BANDS)
        if (sample.value >= b.minLux * 1000) label = b.label;   // integer millilux, exact edges
    return label;
}

/*
 * relativeMoisture: the hub analysis's relative moisture, if it provides
 * one (soil_relative_moisture_pct, a whole number 0-100, on its advice
 * line): { text, fromHub } (fromHub: the text comes from the advice line,
 * a percentage or an unreadable value). Absent -> "Calibration needed"; any other value
 * is shown as unreadable, not guessed. The page never computes a
 * percentage: that belongs to the hub's analysis, from measured dry and
 * wet references.
 */
export function relativeMoisture(advice) {
    const v = advice ? advice.soil_relative_moisture_pct : undefined;
    if (!present(v))
        return { text: "Calibration needed (no measured dry and wet soil references)", fromHub: false };
    if (!/^(100|[1-9]?[0-9])$/.test(String(v)))
        return { text: `hub value unreadable (${String(v).slice(0, 16)})`, fromHub: true };
    return { text: `${v}% relative moisture (hub analysis; not volumetric water content)`, fromHub: true };
}

/*
 * SOIL_BANDS: the descriptive soil bands the hub's analysis can write as
 * soil_moisture_band (plant_moisture_band_name in
 * src/analysis/plant_analysis.c), driest first. The page only recognises
 * these names; the hub alone chooses the band from its median.
 */
export const SOIL_BANDS = Object.freeze([
    "VERY_DRY", "NEEDS_WATER", "GETTING_DRY", "HEALTHY_DAMP", "MOIST", "VERY_WET",
]);

/*
 * soilBand: the hub analysis's descriptive soil band and the raw median
 * it came from, as { text, fromHub } (fromHub: the text comes from the
 * advice line, so it must carry that line's label and freshness). Nothing
 * is computed here. A hub that writes no soil_moisture_band (older than
 * PR #44) gets "not reported"; "none" means no median yet; any other
 * value outside SOIL_BANDS is shown as unreadable, not guessed. The raw
 * median always goes beside the band. The band is ALWAYS called
 * provisional: its limits are fixed team-chosen counts
 * (PLANT_MOISTURE_*_MIN_COUNTS), and soil_moisture_refs describes only the
 * percentage estimate's ends (soil_estimate_refs_measured in the hub), so
 * "measured" there does not make the band limits measured.
 */
export function soilBand(advice) {
    if (!advice) return { text: "no advice line yet", fromHub: false };
    const b = advice.soil_moisture_band;
    if (b === undefined || b === null || b === "")
        return { text: "not reported by this hub version", fromHub: false };
    if (b === "none") return { text: "none yet (the hub has no soil median)", fromHub: true };
    if (!SOIL_BANDS.includes(b))
        return { text: `hub value unreadable (${String(b).slice(0, 16)})`, fromHub: true };
    const m = String(advice.soil_median_counts);
    const median = /^(0|[1-9][0-9]{0,3})$/.test(m) && Number(m) <= 4095
        ? `${m} raw counts` : `unreadable (${m.slice(0, 16)})`;
    return { text: `${b} (hub median ${median}; provisional reference band, not a calibration of this soil)`,
        fromHub: true };
}

/* lightTotal: the hub's 24-hour light total in lux-hours, or null. */
export function lightTotal(advice) {
    if (!advice || !present(advice.light_mlx_hours_24h)) return null;
    const luxH = Number(advice.light_mlx_hours_24h) / 1000;   // millilux-hours
    if (!Number.isFinite(luxH)) return null;
    return `last 24 complete hours: ${luxH.toFixed(1)} lux-hours, ` +
        `${advice.light_coverage_pct_24h ?? "?"}% covered (${advice.light ?? "not judged"})`;
}

/* formatAge: seconds as "12 s", "4 min 3 s", "2 h 5 min", "3 d 1 h". */
export function formatAge(seconds) {
    if (typeof seconds !== "number" || !isFinite(seconds) || seconds < 0)
        return "unknown";
    const s = Math.floor(seconds);
    if (s < 60) return `${s} s`;
    if (s < 3600) return `${Math.floor(s / 60)} min ${s % 60} s`;
    if (s < 86400) return `${Math.floor(s / 3600)} h ${Math.floor((s % 3600) / 60)} min`;
    return `${Math.floor(s / 86400)} d ${Math.floor((s % 86400) / 3600)} h`;
}

/* formatBytes: bytes in binary units. */
export function formatBytes(n) {
    if (typeof n !== "number" || n < 0)
        return "unknown";
    const units = ["B", "KiB", "MiB", "GiB", "TiB"];
    let i = 0;
    let v = n;
    while (v >= 1024 && i < units.length - 1) {
        v /= 1024;
        i++;
    }
    return `${v.toFixed(i === 0 ? 0 : 1)} ${units[i]}`;
}

/*
 * displayedFreshness: a reading's freshness as the page may show it. Ages
 * are measured against the snapshot's own clock, so they stop growing when
 * the exporter stops: unless the snapshot itself is CURRENT and was read
 * without error, a reading is never shown as CURRENT.
 */
export function displayedFreshness(readingFresh, snapshotFresh, readError) {
    if (snapshotFresh.state === "CURRENT" && !readError) return readingFresh;
    if (readingFresh.state === "STALE" && readingFresh.ageS === null)
        return readingFresh;
    if (readingFresh.state === "STALE")
        return { state: "STALE", ageS: null, reason: `older than ${formatAge(readingFresh.ageS)} (exporter not updating)` };
    return { state: "UNKNOWN", ageS: null, reason: "exporter not updating: reading age unknown" };
}

/* formatWallNs: a wall-clock time in ns as ISO text, or a note if invalid. */
export function formatWallNs(wallNs) {
    const ms = Number(wallNs) / 1e6;
    if (!wallNs || !Number.isFinite(ms) || Math.abs(ms) > 8.64e15) return "no valid wall time";
    return new Date(ms).toISOString();
}

/*
 * snapshotFreshness: is the exporter still writing? (browser clock only)
 * lastChangeMs is when this page saw `seq` CHANGE; the first snapshot read
 * proves nothing (a hung exporter leaves its last file behind), so until a
 * change is seen the state is UNKNOWN, and STALE once SNAPSHOT_STALE_MS has
 * passed since firstReadMs without any change.
 */
export function snapshotFreshness(lastChangeMs, nowMs, firstReadMs) {
    if (typeof lastChangeMs !== "number") {
        if (typeof firstReadMs === "number" && nowMs - firstReadMs > SNAPSHOT_STALE_MS)
            return { state: "STALE", ageS: null, reason: "no update seen since the page opened" };
        return { state: "UNKNOWN", ageS: null, reason: "waiting to see the exporter update" };
    }
    const ageS = (nowMs - lastChangeMs) / 1000;
    return { state: nowMs - lastChangeMs > SNAPSHOT_STALE_MS ? "STALE" : "CURRENT", ageS, reason: null };
}

/*
 * exporterStatus: the header badge and banner for the exporter. A missing
 * snapshot file means the exporter is not running (systemd removes its
 * runtime directory when it stops); it never reads as "checking".
 */
export function exporterStatus(hasSnapshot, fresh, readError, missing) {
    const tail = hasSnapshot
        ? " The values below are from its last snapshot and are shown as STALE or UNKNOWN."
        : "";
    if (missing)
        return { badge: { text: "EXPORTER NOT RUNNING", kind: "stale" },
                 banner: "The exporter is not running: its snapshot file is gone (it is removed when plant-monitor-view stops). Nothing on this page is current." + tail };
    if (readError)
        return { badge: { text: "EXPORTER UNREADABLE", kind: "stale" },
                 banner: `The exporter's snapshot cannot be read (${readError}). Nothing on this page is current.` + tail };
    if (fresh.state === "STALE")
        return { badge: { text: "EXPORTER STALE", kind: "stale" },
                 banner: hasSnapshot ? "The exporter is not updating the snapshot. Nothing below is current; readings are shown as STALE or UNKNOWN." : null };
    if (fresh.state === "UNKNOWN")
        return { badge: { text: "CHECKING EXPORTER", kind: "unknown" },
                 banner: hasSnapshot ? "Checking that the exporter is updating (a few seconds). Until then no reading is shown as CURRENT." : null };
    return { badge: null, banner: null };
}

/*
 * observeSeq: page state after one snapshot read. Only a change of `seq`
 * after the first read sets lastChangeMs.
 */
export function observeSeq(st, seq, nowMs) {
    if (st.firstReadMs === null) return { ...st, firstReadMs: nowMs, lastSeq: seq };
    if (seq === st.lastSeq) return st;
    return { ...st, lastSeq: seq, lastChangeMs: nowMs };
}

/* Log states that would mean the process is alive right now. */
const LIVE_PROCESS_STATES = new Set(["running", "starting", "degraded", "hung"]);

/*
 * unitActiveState: true if the product unit is active, false if it is
 * inactive, failed or waiting to restart after a crash (auto-restart),
 * null when unknown or changing (no override then).
 */
export function unitActiveState(unit) {
    if (!unit || typeof unit.active !== "string") return null;
    if (unit.sub === "auto-restart") return false;   // crashed, waiting to restart
    if (unit.active === "active") return true;
    if (unit.active === "inactive" || unit.active === "failed") return false;
    return null;
}

/*
 * liveness: the shown state of one process row. A state replayed from a
 * supervisor log that is still being caught up is history, never current
 * liveness; an inactive product unit overrides any live log state; and a
 * live log state is "unknown" while the exporter is not current. logState
 * is the log's own state (before the page's "stopped").
 */
function liveness(shown, logState, catchingUp, unitActive, exporterCurrent) {
    if (catchingUp)
        return { state: "catching up", kind: "unknown", logState };
    if (LIVE_PROCESS_STATES.has(shown)) {
        if (unitActive === false)
            return { state: "not running", kind: "stopped", logState };
        if (!exporterCurrent)
            return { state: "unknown", kind: "unknown", logState };
    }
    return { state: shown, kind: shown, logState: null };
}

/*
 * processRows: one row for the supervisor or a child, from the
 * supervisor-log state. "Stopped" when the supervisor exited; "catching up"
 * while the supervisor log is being replayed; "not running" when the
 * product unit is not running but the log ends in a live state; "unknown"
 * for a live log state while the exporter is not current.
 */
export function processRows(supervisorState, logs, nowMonoNs, unitActive = null, exporterCurrent = true) {
    const catchingUp = !!(logs && logs.supervisor && logs.supervisor.catching_up);
    const sup = (supervisorState && supervisorState.supervisor) || {};
    const children = (supervisorState && supervisorState.children) || {};
    const rows = [{
        name: "supervisor",
        ...liveness(sup.state || "unknown", sup.state || "unknown", catchingUp, unitActive, exporterCurrent),
        pid: sup.pid ?? null,
        restarts: null,
        hangs: null,
        degraded: null,
        lastLineAgeS: logAgeS(logs, "supervisor", nowMonoNs),
    }];
    for (const name of ["hub", "light", "soil"]) {
        const c = children[name] || {};
        let state = c.state || "unknown";
        if (sup.state === "exited" && state !== "exited")
            state = "stopped";
        rows.push({
            name,
            ...liveness(state, c.state || "unknown", catchingUp, unitActive, exporterCurrent),
            pid: c.pid ?? null,
            restarts: typeof c.starts === "number" ? Math.max(0, c.starts - 1) : null,
            hangs: c.hangs ?? null,
            degraded: c.degraded ?? null,
            recovered: c.recovered ?? null,
            lastExit: c.exit || null,
            lastLineAgeS: logAgeS(logs, name, nowMonoNs),
        });
    }
    return rows;
}

/* logAgeS: seconds since a log's last line with a mono_ns, or null. */
export function logAgeS(logs, source, nowMonoNs) {
    const log = logs && logs[source];
    if (!log)
        return null;
    const age = ageNs(nowMonoNs, log.last_mono_ns);
    return age === null ? null : age / 1e9;
}

/* lineEvent: the event= name of a log line, or "". */
export function lineEvent(line) {
    const m = / event=([A-Za-z0-9_]+)/.exec(line);
    return m ? m[1] : null;
}

/*
 * filterLines: recent lines from the chosen sources, optionally only one
 * event name, newest last, at most `max` (bounded by LOG_VIEW_MAX).
 */
export function filterLines(logs, sources, eventName, max) {
    const limit = Math.min(typeof max === "number" ? max : 200, LOG_VIEW_MAX);
    const out = [];
    for (const source of sources) {
        const log = logs && logs[source];
        if (!log || !Array.isArray(log.recent))
            continue;
        for (const line of log.recent) {
            if (eventName && lineEvent(line) !== eventName)
                continue;
            const m = / mono_ns=(\d+)/.exec(line);
            out.push({ source, line, mono: m ? Number(m[1]) : 0 });
        }
    }
    out.sort((a, b) => a.mono - b.mono);
    return out.slice(-limit);
}

/*
 * unitObjectPath: the systemd D-Bus object path of a unit name
 * (bytes other than [A-Za-z0-9] become _xx; so does a leading digit).
 */
export function unitObjectPath(unitName) {
    let out = "";
    const bytes = new TextEncoder().encode(unitName);
    bytes.forEach((b, i) => {
        const c = String.fromCharCode(b);
        const alnum = /[A-Za-z0-9]/.test(c) && !(i === 0 && /[0-9]/.test(c));
        out += alnum ? c : "_" + b.toString(16).padStart(2, "0");
    });
    return "/org/freedesktop/systemd1/unit/" + out;
}

/* timelineText: one fault/recovery event as short text. */
export function timelineText(e) {
    const f = e.fields || {};
    const keys = ["name", "pid", "signal", "exit_status", "end", "state",
                  "attempt", "failures", "delay_ns", "after_ns", "result",
                  "reason", "status", "sensor", "previous_last_source_sequence",
                  "first_source_sequence"];
    const parts = keys.filter(k => f[k] !== undefined).map(k => `${k}=${f[k]}`);
    return `${e.source} ${e.event} ${parts.join(" ")}`.trim();
}
