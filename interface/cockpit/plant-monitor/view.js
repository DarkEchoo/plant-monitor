/*
 * view.js: the read-only plant-monitor Cockpit page.
 *
 * It reads ONE file, the exporter's snapshot (bounded with max_read_size),
 * and the product unit's properties over D-Bus (Properties.GetAll only).
 * It starts no process, writes nothing, asks for no administrative access
 * and has no control that changes the product. All text from logs is
 * shown with textContent, never as HTML.
 */
import {
    labelBadge, bootRelation, readingFreshness, storageStage, sameReading,
    formatReading, failedText, soilInterpretation, lightTotal, adviceFreshness,
    lightBand, relativeMoisture, soilBand, formatAge, formatBytes, snapshotFreshness, processRows,
    exporterStatus, unitActiveState,
    displayedFreshness, formatWallNs, observeSeq, ageNs,
    filterLines, unitObjectPath, timelineText, LOG_VIEW_MAX,
} from "./parse.js";

const SNAPSHOT_PATH = "/run/plant-monitor-view/snapshot.json";
const SNAPSHOT_MAX_BYTES = 600 * 1024;
const POLL_MS = 5000;
const UNIT_POLL_MS = 15000;

const state = {
    snapshot: null,
    seen: { firstReadMs: null, lastSeq: null, lastChangeMs: null },
    readError: null,
    snapshotMissing: false,
    inFlight: false,
    unit: null,
    unitError: null,
    logSources: new Set(["supervisor", "hub", "light", "soil"]),
    logEvent: "",
    logMax: 200,
    paused: false,
};

/* el: a new element with an optional class and text (never HTML). */
function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined && text !== null) e.textContent = String(text);
    return e;
}

/* badge: a small coloured label. */
function badge(text, kind) {
    return el("span", "badge badge-" + (kind || String(text).toLowerCase()), text);
}

/* section: replace a section's body with new content. */
function section(id, ...children) {
    const body = document.getElementById(id);
    body.replaceChildren(...children);
}

/* table: a simple table from header names and row arrays. */
function table(headers, rows) {
    const t = el("table", "pm-table");
    const tr = el("tr");
    headers.forEach(h => tr.appendChild(el("th", null, h)));
    t.appendChild(el("thead")).appendChild(tr);
    const tb = el("tbody");
    rows.forEach(r => {
        const row = el("tr");
        r.forEach(c => {
            const td = el("td");
            if (c instanceof Node) td.appendChild(c); else td.textContent = c ?? "—";
            row.appendChild(td);
        });
        tb.appendChild(row);
    });
    t.appendChild(tb);
    return t;
}

/* readSnapshot: one bounded read of the snapshot (skipped if busy/hidden). */
function readSnapshot() {
    if (state.inFlight || document.hidden) return;
    state.inFlight = true;
    cockpit.file(SNAPSHOT_PATH, { syntax: JSON, max_read_size: SNAPSHOT_MAX_BYTES })
        .read()
        .then(content => {
            state.snapshotMissing = content === null;
            state.readError = content === null ? "snapshot file not found" : null;
            if (content !== null) {
                state.seen = observeSeq(state.seen, content.seq, Date.now());
                state.snapshot = content;
            }
            state.inFlight = false;
            render();
        })
        .catch(err => {
            state.snapshotMissing = false;
            state.readError = (err && (err.message || err.problem)) || String(err);
            state.inFlight = false;
            render();
        });
}

/* readUnit: the product unit's state (read-only property query). */
function readUnit() {
    const unitName = state.snapshot && state.snapshot.service_unit;
    if (!unitName || document.hidden) return;
    const client = cockpit.dbus("org.freedesktop.systemd1", { bus: "system" });
    const path = unitObjectPath(unitName);
    Promise.all([
        client.call(path, "org.freedesktop.DBus.Properties", "GetAll", ["org.freedesktop.systemd1.Unit"]),
        client.call(path, "org.freedesktop.DBus.Properties", "GetAll", ["org.freedesktop.systemd1.Service"]),
    ]).then(([[unit], [svc]]) => {
        state.unit = {
            name: unitName,
            active: unit.ActiveState && unit.ActiveState.v,
            sub: unit.SubState && unit.SubState.v,
            file: unit.UnitFileState && unit.UnitFileState.v,
            restarts: svc.NRestarts && svc.NRestarts.v,
            mainPid: svc.MainPID && svc.MainPID.v,
        };
        state.unitError = null;
    }).catch(err => {
        state.unitError = (err && err.message) || String(err);
    }).finally(() => { client.close(); render(); });
}

/* exporterFreshness: snapshot freshness from what this page has seen. */
function exporterFreshness() {
    return snapshotFreshness(state.seen.lastChangeMs, Date.now(), state.seen.firstReadMs);
}

/* renderHeader: data label, snapshot freshness and the product's state. */
function renderHeader(s) {
    const fresh = exporterFreshness();
    const label = labelBadge(s && s.label);
    const parts = [badge(label)];
    parts.push(el("span", "pm-meta", ` snapshot #${s ? s.seq : "—"} · updated ${formatAge(fresh.ageS)} ago `));
    const exp = exporterStatus(!!s, fresh, state.readError, state.snapshotMissing);
    if (exp.badge) parts.push(badge(exp.badge.text, exp.badge.kind));
    if (state.readError && !state.snapshotMissing) parts.push(el("span", "pm-error", " " + state.readError));
    const u = state.unit;
    const unitText = u ? `${u.name}: ${u.active}/${u.sub}, ${u.file}, systemd restarts ${u.restarts}`
        : (state.unitError ? `unit status unavailable: ${state.unitError}` : "unit status: loading");
    parts.push(el("div", "pm-meta", unitText));
    section("pm-header", ...parts);

    const banners = [];
    if (label === "SIMULATED" || label === "MIXED")
        banners.push(el("div", "pm-banner pm-banner-sim", `${label} data: these are not real sensor readings.`));
    const supState = s && s.logs && s.logs.supervisor && s.logs.supervisor.state &&
        s.logs.supervisor.state.supervisor && s.logs.supervisor.state.supervisor.state;
    if (supState === "exited" || (u && u.active && u.active !== "active"))
        banners.push(el("div", "pm-banner pm-banner-stopped",
            "plant-monitor is not running. This page shows the last completed run; its readings are marked STALE (or UNKNOWN when their time or boot cannot be determined)."));
    if (exp.banner)
        banners.push(el("div", "pm-banner pm-banner-stopped", exp.banner));
    section("pm-banners", ...banners);
}

/* stateCell: the shown state, with the replayed log state beside it. */
function stateCell(r) {
    const cell = el("span");
    cell.append(badge(r.state, r.kind), el("span", "pm-mono", ` (${r.state === "catching up" ? "log so far" : "log says"}: ${r.logState})`));
    return cell;
}

/* renderProcesses: supervisor, hub and both captures. */
function renderProcesses(s) {
    const sup = s.logs.supervisor ? s.logs.supervisor.state : {};
    const rows = processRows(sup, s.logs, s.system.mono_ns, unitActiveState(state.unit),
        exporterFreshness().state === "CURRENT" && !state.readError).map(r => [
        r.name, r.logState ? stateCell(r) : badge(r.state, r.kind), r.pid, r.restarts, r.hangs, r.degraded,
        r.lastExit ? `${r.lastExit.signal ? "signal " + r.lastExit.signal : "status " + r.lastExit.exit_status} (${r.lastExit.end})` : "—",
        formatAge(r.lastLineAgeS),
    ]);
    const status = sup && sup.status_line;
    const replaying = s.logs.supervisor && s.logs.supervisor.catching_up;
    const note = el("p", "pm-note",
        (replaying ? "The exporter is still replaying the supervisor log from the start: these rows are history so far, not current process states. " : "") +
        "Per-child heartbeat age is not logged. 'Last log line' is the age of that program's newest line; " +
        (status ? `supervisor status: running=${status.running} restarts=${status.restarts} hangs=${status.hangs} degraded=${status.degraded}` : "no supervisor status line yet"));
    section("pm-processes", table(["Process", "State", "PID", "Restarts", "Hangs", "Degraded", "Last exit", "Last log line"], rows), note);
}

/*
 * readingRow: one table row for a capture sample (the latest valid reading
 * or the latest failed attempt), with its own timestamp and freshness.
 */
function readingRow(s, hub, sensor, kind, sample, boot, stageText) {
    const advice = hub.advice || null;
    const fresh = displayedFreshness(
        readingFreshness(sample, s.system.mono_ns, s.intervals_ns[sensor], boot),
        exporterFreshness(), state.readError);
    return [
        sensor,
        kind,
        sample ? badge(sample.label) : "—",
        kind === "latest failed" ? failedText(sample) : valueText(s, hub, sensor, sample, advice),
        sample ? (sample.valid ? badge("valid", "ok") : badge("INVALID", "bad")) : "—",
        sample ? `${formatWallNs(sample.wall_ns)} (${sample.clock_trust ?? "clock trust unknown"})` : "—",
        sample ? badge(fresh.state, fresh.state.toLowerCase()) : "—",
        !sample ? "—" : fresh.ageS === null ? fresh.reason : formatAge(fresh.ageS),
        stageText,
        fresh.state,
    ];
}

/* valueText: a reading's value with its plain-language description. */
function valueText(s, hub, sensor, sample, advice) {
    const v = formatReading(sample);
    if (!sample) return v;
    if (sensor === "light") {
        const band = lightBand(sample);
        return band ? `${v} · ${band}` : v;
    }
    if (sensor === "soil" && sample.valid) {
        const sb = soilBand(advice);
        const rm = relativeMoisture(advice);
        // the band and any hub percentage come from the advice line, not
        // this sample: they carry the advice's own data label and freshness
        const when = sb.fromHub || rm.fromHub ? ` [${adviceWhen(s, hub, advice)}]` : "";
        return `${v} · hub soil band: ${sb.text} · relative moisture %: ${rm.text}${when}`;
    }
    return v;
}

/* adviceWhen: the hub advice line's data label and freshness, as text. */
function adviceWhen(s, hub, advice) {
    const f = adviceFreshness(advice, bootRelation(s.system.boot_id, hub.boot_id),
        s.system.mono_ns, exporterFreshness(), state.readError);
    const age = f.ageS === null ? f.reason : `${formatAge(f.ageS)} old`;
    return `${labelBadge(advice.label)}, ${f.state}${age ? ": " + age : ""}`;
}

/*
 * renderReadings: for each sensor the latest VALID reading and, apart from
 * it, the latest FAILED attempt, each with its time and freshness; then the
 * hub's own light and soil analysis, repeated as text.
 */
function renderReadings(s) {
    const hub = (s.logs.hub && s.logs.hub.state) || {};
    const rows = [];
    ["light", "soil"].forEach(sensor => {
        const cap = (s.logs[sensor] && s.logs[sensor].state) || {};
        const boot = bootRelation(s.system.boot_id, cap.boot_id);
        const accepted = hub.accepted && hub.accepted[sensor];
        const stage = storageStage(accepted, hub.store_sync);
        // stage of the newest attempt, shown on the row that holds it
        const stageFor = sample => {
            if (!sample || !cap.sample || sample.seq !== cap.sample.seq ||
                sample.mono_ns !== cap.sample.mono_ns) return "—";
            if (stage === "none") return "not seen by the hub";
            return `${sameReading(sample, accepted) ? "this reading" : "latest hub record (seq " + accepted.source_sequence + ")"}: ` +
                (stage === "stored" ? `stored (synced through #${hub.store_sync.last_sequence})` : "accepted through the socket, not yet stored");
        };
        rows.push(readingRow(s, hub, sensor, "latest valid", cap.last_valid, boot, stageFor(cap.last_valid)));
        rows.push(readingRow(s, hub, sensor, "latest failed", cap.last_failed, boot, stageFor(cap.last_failed)));
    });
    const anyCurrent = rows.some(r => r[r.length - 1] === "CURRENT");
    rows.forEach(r => r.pop());
    const advice = hub.advice;
    const notes = [];
    if (!anyCurrent)
        notes.push(el("p", "pm-error", "None of these readings is current: they are the last ones recorded in the logs (or there are none), not live measurements."));
    notes.push(el("p", "pm-note", "Light: lux from the BH1750 datasheet's typical factor (raw count ÷ 1.2), not checked against a reference meter (about ±20%). The band (very dim < 10 lx ≤ dim < 100 ≤ moderate < 1,000 ≤ bright < 10,000 ≤ very bright) describes illumination only, not whether this plant gets enough light; near a band edge the ±20% means either band."));
    notes.push(el("p", "pm-note", "Soil: raw capacitance counts. The hub soil band is a descriptive label that the hub's analysis chooses from its median of recent readings, shown beside that median. Its band limits are provisional reference bands chosen by the team. They are not a calibration of this soil, and a band alone is not proof that the plant needs water: only the hub's advice code (WATER) is a watering instruction. A relative moisture % appears only when the hub provides one from measured dry and wet references; it is not volumetric water content. Until then: Calibration needed."));
    if (advice) {
        const when = adviceWhen(s, hub, advice);
        const total = lightTotal(advice);
        if (total) notes.push(el("p", "pm-note", `Light, hub analysis (${when}): ${total}.`));
        soilInterpretation(advice).forEach((line, i) =>
            notes.push(el("p", "pm-note", `${i === 0 ? `Soil, hub analysis (${when}): ` : ""}${line}`)));
        // also here, so the band shows even when no valid soil sample does
        notes.push(el("p", "pm-note", `Soil band, hub analysis (${when}): ${soilBand(advice).text}`));
        // the Pi's v0.1.0 hub writes no band and has no dry threshold;
        // main's hub (#44, #49) writes both
        notes.push(el("p", "pm-note", advice.soil_moisture_band != null && advice.soil_moisture_band !== ""
            ? "No dry soil point has been measured. The hub's dry threshold and its soil bands are team choices, not a calibration, so the hub lists the threshold as uncalibrated."
            : "This hub version reports no soil band. No dry point has been measured, so there is no dry threshold, no watering trigger and no moisture percentage."));
        notes.push(el("p", "pm-note", `Latest advice (${when}): ${advice.advice || "—"}${advice.uncalibrated ? " · uncalibrated: " + advice.uncalibrated : ""}`));
    } else {
        notes.push(el("p", "pm-note", "No advice line yet, so no soil interpretation."));
    }
    notes.push(el("p", "pm-note", "Each row has its own time. Measured = capture 'sample' line. Accepted = hub 'accepted' line. Stored = covered by a later 'store_sync' (after fdatasync). Verified = storage-dump below."));
    section("pm-readings",
        table(["Sensor", "Reading", "Data", "Value", "Validity", "Measured (Pi wall clock)", "Freshness", "Age", "Storage"], rows),
        ...notes);
}

/* renderTimeline: recent fault and recovery events, oldest first. */
function renderTimeline(s) {
    const list = el("ol", "pm-timeline");
    const events = s.timeline || [];
    if (!events.length) list.appendChild(el("li", null, "No fault or recovery events in the logs read so far."));
    events.forEach(e => {
        const li = el("li");
        li.appendChild(badge(e.label));
        li.appendChild(el("span", "pm-mono", ` mono ${e.mono_ns ?? "none"} `));
        li.appendChild(el("span", null, timelineText(e)));
        list.appendChild(li);
    });
    section("pm-timeline", list, el("p", "pm-note", `Newest ${s.limits.timeline_max} events at most.`));
}

/* renderSystem: uptime, load, memory and disk space. */
function renderSystem(s) {
    const sys = s.system;
    const mem = sys.memory || {};
    const disks = Object.entries(sys.disks || {}).map(([name, d]) =>
        d.error ? `${name}: ${d.error}` : `${name} ${d.path}: ${formatBytes(d.free_bytes)} free of ${formatBytes(d.total_bytes)}`);
    section("pm-system", table(["Uptime", "Load (1/5/15 min)", "CPUs", "Memory available", "Disk"], [[
        formatAge(sys.uptime_s),
        sys.loadavg ? sys.loadavg.join(" / ") : "unknown",
        sys.cpu_count,
        mem.MemAvailable_kb ? `${formatBytes(mem.MemAvailable_kb * 1024)} of ${formatBytes(mem.MemTotal_kb * 1024)}` : "unknown",
        disks.join(" · "),
    ]]));
}

/* dumpAgeText: how long the running storage-dump has been running. */
function dumpAgeText(s) {
    const ns = ageNs(s.system.mono_ns, s.storage.started_mono_ns);
    return ns === null ? "an unknown time" : formatAge(ns / 1e9);
}

/* renderStorage: storage-dump's summary for each storage file. */
function renderStorage(s) {
    const st = s.storage;
    const running = st && st.running
        ? el("p", "pm-note", `storage-dump is running (started ${dumpAgeText(s)} ago); the table shows the previous run.`) : null;
    if (st && st.error) {
        section("pm-storage", el("p", "pm-error", `storage-dump: ${st.error}`), ...(running ? [running] : []));
        return;
    }
    if (!st || !st.files || !st.files.length) {
        section("pm-storage", el("p", "pm-note", st && st.files ? "There is no storage file." : "storage-dump has not finished a run yet."), ...(running ? [running] : []));
        return;
    }
    const rows = st.files.map(f => {
        const sum = f.summary || {};
        const tailNote = Number(sum.tail_bytes) > 0 ? " (partial record at the end: a write may be in progress)" : "";
        return [f.file.split("/").pop(), sum.label ? badge(sum.label) : "—",
            sum.records ?? "—", sum.light ?? "—", sum.soil ?? "—", sum.bad ?? f.bad_lines,
            f.error ? f.error : `exit ${f.exit_status}${tailNote}`];
    });
    section("pm-storage",
        table(["File", "Data", "Records", "Light", "Soil", "Bad", "storage-dump"], rows),
        el("p", "pm-note", `storage-dump runs at most every 5 minutes, in the background, under the exporter's CPU and I/O limits.${st.skipped_files ? ` ${st.skipped_files} older file(s) not dumped.` : ""}`),
        ...(running ? [running] : []));
}

/* renderSoak: soak folders and the newest report files (read-only). */
function renderSoak(s) {
    const soak = s.soak || { folders: [], reports: [] };
    const parts = [el("p", "pm-note", `Soak folders: ${soak.folders.join(", ") || "none"}`)];
    soak.reports.forEach(r => {
        const d = el("details", "pm-report");
        const sum = r.summary ? ` · findings=${r.summary.findings}` : "";
        d.appendChild(el("summary", null, `${r.file}${sum} · stderr ${r.stderr_bytes ?? "?"} B${r.error ? " · " + r.error : ""}`));
        d.appendChild(el("pre", "pm-pre", r.lines.join("\n")));
        parts.push(d);
    });
    section("pm-soak", ...parts);
}

/* renderLogs: bounded, filtered recent lines from the chosen programs. */
function renderLogs(s) {
    if (state.paused) return;
    const lines = filterLines(s.logs, [...state.logSources], state.logEvent.trim(), state.logMax);
    const pre = el("pre", "pm-pre pm-logs");
    pre.textContent = lines.map(l => `[${l.source}] ${l.line}`).join("\n") || "(no matching lines)";
    const meta = Object.values(s.logs).map(l =>
        `${l.path.split("/").pop()}: ${l.exists ? formatBytes(l.size) : "missing"}${l.catching_up ? " (catching up)" : ""}${l.truncations ? `, replaced/truncated ${l.truncations}×` : ""}${l.error ? ", " + l.error : ""}`);
    section("pm-logs-body", pre, el("p", "pm-note", meta.join(" · ")));
}

/* render: redraw every section from the latest snapshot. */
function render() {
    const s = state.snapshot;
    renderHeader(s);
    if (!s) return;
    renderProcesses(s);
    renderReadings(s);
    renderTimeline(s);
    renderSystem(s);
    renderStorage(s);
    renderSoak(s);
    renderLogs(s);
}

/* setupLogControls: process checkboxes, event filter, size and pause. */
function setupLogControls() {
    document.querySelectorAll("input[name=pm-src]").forEach(box => {
        box.addEventListener("change", () => {
            if (box.checked) state.logSources.add(box.value); else state.logSources.delete(box.value);
            render();
        });
    });
    document.getElementById("pm-event").addEventListener("input", e => { state.logEvent = e.target.value; render(); });
    const size = document.getElementById("pm-lines");
    size.max = String(LOG_VIEW_MAX);
    size.addEventListener("change", e => { state.logMax = Math.max(1, Math.min(Math.floor(Number(e.target.value)) || 200, LOG_VIEW_MAX)); render(); });
    document.getElementById("pm-pause").addEventListener("click", e => {
        state.paused = !state.paused;
        e.target.textContent = state.paused ? "Resume log view" : "Pause log view";
        render();
    });
}

/* start: first read, then bounded polling while the page is visible. */
function start() {
    setupLogControls();
    readSnapshot();
    setInterval(readSnapshot, POLL_MS);
    setInterval(readUnit, UNIT_POLL_MS);
    setTimeout(readUnit, 1000);
    setInterval(render, 1000 * 5);
    document.addEventListener("visibilitychange", () => { if (!document.hidden) readSnapshot(); });
}

document.addEventListener("DOMContentLoaded", start);
