#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "soak/kv.h"
#include "soak/report.h"
#include "soak/report_io.h"
#include "storage/record.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the soak report (soak/report.h, soak/report_io.h) and the
 * shared key=value reader (soak/kv.h). Every input is written by the
 * test: hand-built recorder, hub and capture log lines in our formats and
 * storage records built with storage_record_encode. No process, sensor or
 * real soak is used, and every expected number is worked out in a comment
 * from the inputs, never taken from the program's own output.
 */

#define S UINT64_C(1000000000)
#define MS UINT64_C(1000000)
#define T0 (UINT64_C(1000) * S)              /* recorder start, mono */
#define R0 (UINT64_C(1796256000) * S)        /* recorder start, realtime */
#define OUT_CAP (256 * 1024)
#define PATH_CAP 512
#define FD_SCAN_MAX 1024

static char out_text[OUT_CAP];

/* ---- feeding inputs ---- */

/* feed: one formatted line into an input. */
static void feed(soak_report *r, soak_report_input in, const char *fmt, ...)
{
    char line[2048];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    assert(n > 0 && n < (int)sizeof line);
    assert(soak_report_line(r, in, line, (size_t)n) == 0);
}

/* store: one decoded record. */
static void store(soak_report *r, uint8_t type, uint64_t seq, uint64_t mono,
                  uint32_t src_seq, uint16_t flags)
{
    storage_record rec;

    memset(&rec, 0, sizeof rec);
    rec.record_type = type;
    rec.flags = flags;
    rec.sequence = seq;
    rec.monotonic_ns = mono;
    rec.wall_clock_ns = mono == 0 ? 0 : mono + R0 - T0;
    rec.sensor_value = 100;
    rec.source_sequence = src_seq;
    assert(soak_report_record(r, &rec) == 0);
}

/* write_report: the report text in out_text. */
static const char *write_report(soak_report *r)
{
    FILE *f = tmpfile();
    size_t n;

    assert(f != NULL);
    assert(soak_report_write(r, f) == 0);
    rewind(f);
    n = fread(out_text, 1, OUT_CAP - 1, f);
    assert(n < OUT_CAP - 1);
    out_text[n] = '\0';
    assert(fclose(f) == 0);
    return out_text;
}

/* has: the report contains s. */
static int has(const char *s)
{
    return strstr(out_text, s) != NULL;
}

/* count_of: how many times s appears in the report. */
static int count_of(const char *s)
{
    const char *p = out_text;
    int n = 0;

    while ((p = strstr(p, s)) != NULL) {
        n++;
        p += strlen(s);
    }
    return n;
}

/* line_with: the first report line containing s (static buffer). */
static const char *line_with(const char *s)
{
    static char line[4096];
    const char *p = strstr(out_text, s);
    const char *start;
    const char *end;

    if (p == NULL) {
        fprintf(stderr, "missing in report: %s\n%s", s, out_text);
    }
    assert(p != NULL);
    start = p;
    while (start > out_text && start[-1] != '\n') {
        start--;
    }
    end = strchr(p, '\n');
    assert(end != NULL && (size_t)(end - start) < sizeof line);
    memcpy(line, start, (size_t)(end - start));
    line[end - start] = '\0';
    return line;
}

/* line_has: the line containing key also contains want. */
static void line_has(const char *key, const char *want)
{
    const char *l = line_with(key);

    if (strstr(l, want) == NULL) {
        fprintf(stderr, "line: %s\nwanted: %s\n", l, want);
    }
    assert(strstr(l, want) != NULL);
}

/* every_line_starts: every report line starts with prefix. */
static int every_line_starts(const char *prefix)
{
    const char *p = out_text;

    while (*p != '\0') {
        if (strncmp(p, prefix, strlen(prefix)) != 0) {
            return 0;
        }
        p = strchr(p, '\n');
        assert(p != NULL);
        p++;
    }
    return 1;
}

/* same_boot: the recorder, the hub and the light capture all log boot
 * b0, so their monotonic times can be compared. */
static void same_boot(soak_report *r)
{
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start mono_ns=1 "
         "boot_id=b0 realtime_ns=1 interval_ns=60000000000");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
         "boot_id=b0");
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=1 boot_id=b0");
}

/* ---- a clean five-minute run ---- */

/*
 * clean_run: recorder from T0 to T0+301 s (samples every 60 s at T0..T0+300
 * plus a final one at T0+301), the hub, a light capture sampling every
 * 10 s (seq 1-30 at T0+10i) and a soil capture every 60 s (seq 1-5 at
 * T0+60j), every reading stored. The hub syncs at T0+60k+0.5 s (k=1..5)
 * covering the readings taken in [T0+60(k-1), T0+60k).
 */
static void clean_run(soak_report *r, const char *label)
{
    uint64_t seq = 2;          /* 1 is START */
    uint64_t window_first = 2;
    uint64_t k;
    uint64_t i;
    /* a SIMULATED run stores simulated records */
    uint16_t sim = strcmp(label, "SIMULATED") == 0 ? STORAGE_FLAG_SIMULATED
                                                   : 0;

    /* recorder */
    feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=start mono_ns=%"
         PRIu64 " pid=7 boot_id=b0 realtime_ns=%" PRIu64
         " interval_ns=60000000000 max_samples=0", label, T0, R0);
    for (k = 0; k <= 6; k++) {
        uint64_t m = k < 6 ? T0 + k * 60 * S : T0 + 301 * S;

        feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=sample mono_ns=%"
             PRIu64 " sample=%" PRIu64 " realtime_ns=%" PRIu64 " hub=present "
             "light=present soil=present supervisor=not_expected matched=3 "
             "unclassified=0 scan_errors=0%s", label, m, k + 1, m - T0 + R0,
             k == 6 ? " final=1" : "");
        feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=proc mono_ns=%"
             PRIu64 " sample=%" PRIu64 " role=hub pid=10 start_ticks=100 "
             "state=S cpu_ms=%" PRIu64 " %s rss_kb=%" PRIu64 " hwm_kb=1500 "
             "fds=6 restarts=0", label, m, k + 1, 10 * k,
             k == 0 ? "cpu_pct_x100=none cpu_pct_reason=first_sample"
                    : "cpu_pct_x100=2", 1400 + k);
        feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=proc mono_ns=%"
             PRIu64 " sample=%" PRIu64 " role=light pid=11 start_ticks=101 "
             "state=S cpu_ms=0 cpu_pct_x100=0 rss_kb=1300 hwm_kb=1300 "
             "fds=4 restarts=0", label, m, k + 1);
        feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=proc mono_ns=%"
             PRIu64 " sample=%" PRIu64 " role=soil pid=12 start_ticks=101 "
             "state=S cpu_ms=0 cpu_pct_x100=0 rss_kb=1300 hwm_kb=1300 "
             "fds=4 restarts=0", label, m, k + 1);
    }
    feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=counters mono_ns=%"
         PRIu64 " sample=7 source=hub runs=1 counter_lines=31 "
         "unexpected_resets=0 duplicate_samples=0 missing_values=0 valid=1",
         label, T0 + 301 * S);
    feed(r, SOAK_INPUT_RECORDER, "%s proc=recorder event=stop mono_ns=%"
         PRIu64 " reason=signal samples=7 late_wakeups=0 missed_samples=0 "
         "boot_id=b0 boot_changed=0 realtime_ns=%" PRIu64, label,
         T0 + 301 * S, R0 + 301 * S);

    /* hub start */
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=hub_start mono_ns=%" PRIu64
         " dir=d mode=%s", label, T0 - S, label);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=boot_id mono_ns=%" PRIu64
         " boot_id=b0", label, T0 - S);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=store_recovery mono_ns=%"
         PRIu64 " file=f result=OK stage=NONE errno=0 size_bytes=0 "
         "valid_records=0 skipped_records=0 first_skipped_offset=none "
         "damaged_end_offset=none removed_bytes=0 last_valid_sequence=none "
         "next_sequence=1", label, T0 - S);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=store_open mono_ns=%" PRIu64
         " dir=d file=f first_sequence=1", label, T0 - S);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=1 records=1 reason=start", label,
         T0 - S);
    store(r, STORAGE_RECORD_TYPE_START, 1, T0 - S, 0, sim);

    /* captures */
    feed(r, SOAK_INPUT_LIGHT, "%s sensor=light event=hub_sink_open "
         "transport=hub-socket mono_ns=%" PRIu64 " path=s pid=11 boot_id=b0",
         label, T0 - S / 2);
    feed(r, SOAK_INPUT_SOIL, "%s sensor=soil event=hub_sink_open "
         "transport=hub-socket mono_ns=%" PRIu64 " path=s pid=12 boot_id=b0",
         label, T0 - S / 2);

    /* readings in time order: light every 10 s, soil every 60 s */
    for (i = 0; i < 30; i++) {
        uint64_t m = T0 + i * 10 * S;

        if (i > 0 && i % 6 == 0) {          /* the sync for the last minute */
            feed(r, SOAK_INPUT_HUB, "%s proc=hub event=store_sync mono_ns=%"
                 PRIu64 " first_sequence=%" PRIu64 " last_sequence=%" PRIu64
                 " records=%" PRIu64 " reason=age", label, m + S / 2,
                 window_first, seq - 1, seq - window_first);
            window_first = seq;
        }
        feed(r, SOAK_INPUT_LIGHT, "%s sensor=light event=sample seq=%" PRIu64
             " tick=%" PRIu64 " valid=1 value=100 unit=millilux wall_ns=1 "
             "mono_ns=%" PRIu64, label, i + 1, i, m);
        feed(r, SOAK_INPUT_HUB, "%s proc=hub event=accepted mono_ns=%" PRIu64
             " conn=1 sensor=light sequence=%" PRIu64, label, m, seq);
        store(r, STORAGE_RECORD_TYPE_LIGHT, seq++, m, (uint32_t)(i + 1),
              STORAGE_FLAG_VALID | sim);
        if (i % 6 == 0) {
            feed(r, SOAK_INPUT_SOIL, "%s sensor=soil event=sample seq=%"
                 PRIu64 " tick=%" PRIu64 " valid=1 value=800 "
                 "unit=raw_counts mono_ns=%" PRIu64, label, i / 6 + 1, i, m);
            feed(r, SOAK_INPUT_HUB, "%s proc=hub event=accepted mono_ns=%"
                 PRIu64 " conn=2 sensor=soil sequence=%" PRIu64, label, m,
                 seq);
            store(r, STORAGE_RECORD_TYPE_SOIL, seq++, m, (uint32_t)(i / 6 + 1),
                  STORAGE_FLAG_VALID | sim);
        }
    }
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=%" PRIu64 " last_sequence=%" PRIu64
         " records=%" PRIu64 " reason=age", label, T0 + 300 * S + S / 2,
         window_first, seq - 1, seq - window_first);

    /* clean stop */
    feed(r, SOAK_INPUT_LIGHT, "%s sensor=light event=exit result=STOPPED "
         "errno=0 mono_ns=%" PRIu64, label, T0 + 300 * S + 800 * MS);
    feed(r, SOAK_INPUT_SOIL, "%s sensor=soil event=exit result=STOPPED "
         "errno=0 mono_ns=%" PRIu64, label, T0 + 300 * S + 800 * MS);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=stopping mono_ns=%" PRIu64
         " reason=signal", label, T0 + 300 * S + 900 * MS);
    feed(r, SOAK_INPUT_HUB, "%s proc=hub event=exit mono_ns=%" PRIu64
         " status=0", label, T0 + 300 * S + 950 * MS);
}

/* test_clean_run: every count, the latency arithmetic and no findings. */
static void test_clean_run(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    assert(r != NULL);
    clean_run(r, "LIVE");
    write_report(r);
    assert(every_line_starts("LIVE report="));
    line_has("report=run ", " boot_id=b0 start_mono_ns=1000000000000 ");
    line_has("report=run ", " stop=yes stop_mono_ns=1301000000000 ");
    line_has("report=run ", " stop_reason=signal duration_ns=301000000000 "
             "boot_changed=0 hub_boot=match capture_boot=match "
             "uninterrupted=yes");
    /* 7 samples; expected floor(301/60)+1 = 6, plus the final one */
    line_has("report=recorder ", " samples=7 expected_samples=7 "
             "interval_ns=60000000000 max_spacing_ns=60000000000 "
             "spacing_gaps=0 late_lines=0 missed_samples=0 "
             "scan_error_samples=0 log_errors=0 log_truncations=0 "
             "recorder_errors=0 final_sample=yes");
    line_has("report=process role=hub ", " present=7 missing=0 duplicate=0 "
             "zombie=0 stopped=0 unknown=0 restarts=0 instances=1 "
             "instances_not_listed=0 missing_periods=0");
    line_has("report=process role=supervisor ", " present=0 missing=0 ");
    /* hub: cpu_ms 0..60, pct 2 on samples 2-7, rss 1400..1406 */
    line_has("report=instance role=hub ", " pid=10 start_ticks=100 "
             "first_mono_ns=1000000000000 last_mono_ns=1301000000000 "
             "samples=7 cpu_ms_first=0 cpu_ms_last=60 cpu_pct_x100_min=2 "
             "cpu_pct_x100_mean=2 cpu_pct_x100_max=2 cpu_pct_samples=6 "
             "rss_kb_first=1400 rss_kb_min=1400 rss_kb_max=1406 "
             "rss_kb_last=1406 hwm_kb_max=1500 fds_first=6 fds_max=6 "
             "fds_last=6 unreadable_values=0");
    line_has("report=runs program=hub ", " starts=1 exits=1 exit_nonzero=0 "
             "no_exit=0");
    line_has("report=runs program=light ", " starts=1 exits=1 "
             "exit_not_stopped=0 no_exit=0");
    line_has("report=storage ", " files=0 records=36 bad=0 tail_bytes=0 "
             "sequence_breaks=0 start_records=1 light_records=30 "
             "soil_records=5 simulated_records=0");
    line_has("report=recovery ", " events=1 not_ok=0 last_skipped_records=0 "
             "store_bad_records=0 skipped_match=yes removed_bytes_total=0");
    /* planned: the slots that start in the 301 s window, ceil(301 / 10) =
     * 31 light and ceil(301 / 60) = 6 soil. The captures stop at T0+300.8,
     * just before the slots at T0+300, so 30 and 5 were attempted. */
    line_has("report=readings sensor=light ", " interval_ns=10000000000 "
             "planned=31 attempts=30 sample_lines=30 sample_seq_gaps=0 "
             "capture_runs=1 stored=30 stored_valid=30 stored_invalid=0 "
             "matched=30 mismatched=0 sampled_not_stored=0 lost=0 unknown=0 "
             "stored_without_sample=0 sample_no_time=0 stored_no_time=0 "
             "hub_drops=0 "
             "hub_accepted_lines=30 hub_rejected_lines=0");
    line_has("report=readings sensor=soil ", " planned=6 attempts=5 ");
    /* light: first at T0 (0 s after start), last at T0+290 (11 s before
     * the stop at T0+301); soil last at T0+240 (61 s) */
    line_has("report=losses sensor=light ", " detected_gaps=0 "
             "detected_missing=0 possible_capture_restarts=0 "
             "possible_hub_restarts=0 possible_gap_lines=0 time_gaps=0 "
             "time_gap_missing_estimate=0 unknown_start_ns=0 "
             "unknown_end_ns=11000000000");
    line_has("report=losses sensor=soil ", " unknown_end_ns=61000000000");
    /* light latencies per minute: 60.5, 50.5, ..., 10.5 s, five minutes:
     * min 10.5, nearest-rank p50 (15th of 30) 30.5, p95 (29th) 60.5,
     * max 60.5, mean 1065/30 = 35.5 s */
    line_has("report=latency sensor=light ", " status=ok measured=30 "
             "no_time=0 no_sync=0 min_ns=10500000000 p50_ns=30500000000 "
             "p95_ns=60500000000 max_ns=60500000000 mean_ns=35500000000");
    /* soil at the start of each minute: all 60.5 s */
    line_has("report=latency sensor=soil ", " measured=5 no_time=0 "
             "no_sync=0 min_ns=60500000000 p50_ns=60500000000 "
             "p95_ns=60500000000 max_ns=60500000000 mean_ns=60500000000");
    line_has("report=counts source=hub ", " counters_valid=1 "
             "unexpected_resets=0 duplicate_samples=0");
    line_has("report=counts source=light ", " counters_valid=unknown ");
    line_has("report=cross_check sensor=light ", " hub_accepted_lines=30 "
             "stored=30 match=yes");
    assert(!has("report=finding"));
    line_has("report=summary ", " findings=0");
    assert(!soak_report_input_failed(r));
    soak_report_destroy(r);
}

/* test_simulated_and_mixed: SIMULATED inputs label every line; LIVE and
 * SIMULATED together are MIXED and a finding. */
static void test_simulated_and_mixed(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    clean_run(r, "SIMULATED");
    write_report(r);
    assert(every_line_starts("SIMULATED report="));
    line_has("report=finding code=simulated_data", " simulated_lines=");
    soak_report_destroy(r);

    r = soak_report_create(10 * S, 60 * S);
    clean_run(r, "LIVE");
    feed(r, SOAK_INPUT_SOIL, "SIMULATED sensor=soil event=heartbeat tick=1");
    feed(r, SOAK_INPUT_HUB, "warning without a label event=x");
    write_report(r);
    assert(every_line_starts("MIXED report="));
    feed(r, SOAK_INPUT_RECORDER, "UNKNOWN proc=recorder event=x mono_ns=1");
    write_report(r);
    line_has("report=inputs input=soil ", " live=7 simulated=1 "
             "unknown_label=0 unlabeled=0");
    line_has("report=inputs input=hub ", " unknown_label=0 unlabeled=1");
    /* the recorder's UNKNOWN label is not a missing label */
    line_has("report=inputs input=recorder ", " unknown_label=1 "
             "unlabeled=0");
    assert(has("report=finding code=mixed_labels"));
    soak_report_destroy(r);
}

/* test_capture_killed: the light capture is killed after seq 8; 7 and 8
 * were sampled but never stored (lost before the last sync), it restarts
 * 30 s later with seq 1. */
static void test_capture_killed(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);
    uint64_t i;
    uint64_t seq = 2;

    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start mono_ns=%"
         PRIu64 " boot_id=b0 realtime_ns=%" PRIu64 " interval_ns=60000000000",
         T0, R0);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=1 hub=present light=present soil=not_expected "
         "supervisor=not_expected", T0);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=proc mono_ns=%"
         PRIu64 " sample=1 role=light pid=11 start_ticks=101 state=S "
         "cpu_ms=0 cpu_pct_x100=none cpu_pct_reason=first_sample rss_kb=1 "
         "hwm_kb=1 fds=4 restarts=0", T0);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=2 hub=present light=missing soil=not_expected "
         "supervisor=not_expected", T0 + 60 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=missing "
         "mono_ns=%" PRIu64 " sample=2 role=light missing_samples=1",
         T0 + 60 * S);
    /* an unknown sample (unreadable /proc) does not end the period */
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=3 hub=unknown light=unknown soil=unknown "
         "supervisor=unknown scan_errors=1", T0 + 80 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=4 hub=present light=missing soil=not_expected "
         "supervisor=not_expected", T0 + 100 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=5 hub=present light=present soil=not_expected "
         "supervisor=not_expected", T0 + 120 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=restart "
         "mono_ns=%" PRIu64 " sample=3 role=light old_pid=11 "
         "old_start_ticks=101 pid=21 start_ticks=9000 missing_samples=1 "
         "restarts=1", T0 + 120 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=proc mono_ns=%"
         PRIu64 " sample=3 role=light pid=21 start_ticks=9000 state=S "
         "cpu_ms=0 cpu_pct_x100=none cpu_pct_reason=restarted rss_kb=2 "
         "hwm_kb=2 fds=4 restarts=1", T0 + 120 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=stop mono_ns=%"
         PRIu64 " reason=signal boot_id=b0 boot_changed=0 realtime_ns=1",
         T0 + 150 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=hub_start mono_ns=1");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
         "boot_id=b0");
    store(r, STORAGE_RECORD_TYPE_START, 1, T0 - S, 0, 0);

    /* run 1: seq 1-8 at T0+10(i-1); 1-6 stored */
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=1 boot_id=b0");
    for (i = 1; i <= 8; i++) {
        uint64_t m = T0 + (i - 1) * 10 * S;

        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=%"
             PRIu64 " valid=1 mono_ns=%" PRIu64, i, m);
        if (i <= 6) {
            store(r, STORAGE_RECORD_TYPE_LIGHT, seq++, m, (uint32_t)i,
                  STORAGE_FLAG_VALID);
        }
    }
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_drop mono_ns=%"
         PRIu64 " reason=socket_full", T0 + 70 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=7 records=7 reason=age",
         T0 + 100 * S);
    /* run 2 after the kill: seq 1-3 at T0+100, 110, 120 */
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=1 boot_id=b0");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=possible_gap mono_ns=1 "
         "sensor=light conn=3 previous_last_source_sequence=6 "
         "first_source_sequence=1");
    for (i = 1; i <= 3; i++) {
        uint64_t m = T0 + (90 + i * 10) * S;

        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=%"
             PRIu64 " valid=1 mono_ns=%" PRIu64, i, m);
        store(r, STORAGE_RECORD_TYPE_LIGHT, seq++, m, (uint32_t)i,
              STORAGE_FLAG_VALID);
    }
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=8 last_sequence=10 records=3 reason=close",
         T0 + 140 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=%" PRIu64
         " status=0", T0 + 141 * S);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=exit result=STOPPED "
         "mono_ns=1");
    write_report(r);

    line_has("report=process role=light ", " present=2 missing=2 ");
    line_has("report=process role=light ", " restarts=1 instances=2 "
             "instances_not_listed=0 missing_periods=1");
    assert(count_of("report=missing_period ") == 1);
    line_has("report=missing_period role=light ", " from_mono_ns="
             "1060000000000 to_mono_ns=1120000000000 samples=2");
    line_has("report=instance role=light pid=21 ", " start_ticks=9000 ");
    line_has("report=runs program=light ", " starts=2 exits=1 "
             "exit_not_stopped=0 no_exit=1");
    /* 11 sample lines, 9 stored, 2 sampled-not-stored, both before the
     * last sync (T0+140) so both lost */
    line_has("report=readings sensor=light ", " attempts=11 sample_lines=11 "
             "sample_seq_gaps=0 capture_runs=2 stored=9 stored_valid=9 "
             "stored_invalid=0 matched=9 mismatched=0 sampled_not_stored=2 "
             "lost=2 unknown=0 stored_without_sample=0 sample_no_time=0 "
             "stored_no_time=0 hub_drops=1 ");
    assert(has("report=not_stored sensor=light source_sequence=7 "
               "mono_ns=1060000000000 class=lost"));
    assert(has("report=not_stored sensor=light source_sequence=8 "
               "mono_ns=1070000000000 class=lost"));
    /* stored source seq 6 then 1: a capture restart; the 50 s gap from
     * T0+50 to T0+100 is over 15 s and is 4 readings */
    line_has("report=losses sensor=light ", " detected_gaps=0 "
             "detected_missing=0 possible_capture_restarts=1 "
             "possible_hub_restarts=0 possible_gap_lines=1 time_gaps=1 "
             "time_gap_missing_estimate=4 ");
    assert(has("report=time_gap sensor=light from_mono_ns=1050000000000 "
               "to_mono_ns=1100000000000 gap_ns=50000000000 "
               "missing_estimate=4"));
    line_has("report=finding code=readings_lost", " sensor=light count=2");
    line_has("report=finding code=process_restart", " role=light count=1");
    line_has("report=finding code=process_missing", " role=light samples=2");
    line_has("report=finding code=time_gap", " sensor=light count=1");
    assert(has("report=finding code=run_without_exit program=light "
               "count=1"));
    /* the hub log has no accepted lines but 9 light records are stored */
    line_has("report=cross_check sensor=light ", " hub_accepted_lines=0 "
             "stored=9 match=no");
    assert(has("report=finding code=cross_check_mismatch sensor=light "
               "hub_accepted_lines=0 stored=9"));
    /* no stored soil and no soil capture log at all */
    line_has("report=readings sensor=soil ", " attempts=unknown ");
    soak_report_destroy(r);
}

/* test_unknown_after_last_sync: a reading sampled after the hub's last
 * sync and never stored is unknown, not lost (it may still have been in
 * flight); one sampled before it is lost. Without boot IDs the capture
 * and hub times cannot be compared, so both are unknown. */
static void test_unknown_after_last_sync(void)
{
    soak_report *r;
    int with_boot;

    for (with_boot = 1; with_boot >= 0; with_boot--) {
        r = soak_report_create(10 * S, 60 * S);
        if (with_boot) {
            same_boot(r);
        }
        /* seq 1 stored at T0; seq 2 (T0+2 s) lost before the sync at
         * T0+5 s; seq 3 at T0+10 s after it */
        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
             "mono_ns=%" PRIu64, T0);
        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=2 "
             "mono_ns=%" PRIu64, T0 + 2 * S);
        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=3 "
             "mono_ns=%" PRIu64, T0 + 10 * S);
        feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%"
             PRIu64 " first_sequence=1 last_sequence=1 records=1 "
             "reason=age", T0 + 5 * S);
        /* the hub has finished, so nothing is still in flight */
        feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=%" PRIu64
             " status=0", T0 + 20 * S);
        store(r, STORAGE_RECORD_TYPE_LIGHT, 1, T0, 1, STORAGE_FLAG_VALID);
        write_report(r);
        line_has("report=readings sensor=light ", " sampled_not_stored=2 ");
        assert(has("report=not_stored sensor=light source_sequence=3 "
                   "mono_ns=1010000000000 class=unknown"));
        if (with_boot) {
            line_has("report=readings sensor=light ", " lost=1 unknown=1 ");
            assert(has("report=not_stored sensor=light source_sequence=2 "
                       "mono_ns=1002000000000 class=lost"));
            /* stored at T0, synced at T0+5 s */
            line_has("report=latency sensor=light ", " status=ok "
                     "measured=1 no_time=0 no_sync=0 min_ns=5000000000 ");
        } else {
            line_has("report=readings sensor=light ", " lost=0 unknown=2 ");
            assert(has("report=not_stored sensor=light source_sequence=2 "
                       "mono_ns=1002000000000 class=unknown"));
            line_has("report=finding code=readings_unknown", " sensor=light "
                     "count=2");
            line_has("report=latency sensor=light ", " status=unknown "
                     "reason=boot_id_missing");
            line_has("report=losses sensor=light ", " time_gaps=unknown ");
            assert(has("report=finding code=latency_unknown sensor=light "
                       "reason=boot_id_missing"));
            line_has("report=run ", " hub_boot=unknown capture_boot=unknown ");
            /* no recorder log: run facts unknown, and a finding */
            line_has("report=run ", " boot_id=none ");
            line_has("report=run ", " uninterrupted=unknown");
            line_has("report=readings sensor=light ", " planned=unknown ");
            assert(has("report=finding code=no_stop"));
        }
        soak_report_destroy(r);
    }
}

/* test_hub_not_finished: the same readings while the hub has not logged
 * its exit: a reading sampled before the last sync may still be in the
 * hub's batch, so it is unknown, not lost. */
static void test_hub_not_finished(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    same_boot(r);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=hub_start mono_ns=1");
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
         "mono_ns=%" PRIu64, T0);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=2 "
         "mono_ns=%" PRIu64, T0 + 2 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=1 records=1 reason=age",
         T0 + 5 * S);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 1, T0, 1, STORAGE_FLAG_VALID);
    write_report(r);
    line_has("report=readings sensor=light ", " sampled_not_stored=1 lost=0 "
             "unknown=1 ");
    assert(has("report=not_stored sensor=light source_sequence=2 "
               "mono_ns=1002000000000 class=unknown"));
    soak_report_destroy(r);
}

/* test_detected_gaps: stored source sequences skip within a run (2 -> 5:
 * 3 and 4 missing) and a new run starts above 1 (first saved 3: 1 and 2
 * missing); a capture log with skipped seq makes attempts unknown. */
static void test_detected_gaps(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);
    static const uint32_t src[] = { 1, 2, 5, 3 };
    size_t i;

    for (i = 0; i < 4; i++) {
        store(r, STORAGE_RECORD_TYPE_LIGHT, i + 1, T0 + i * 10 * S, src[i],
              STORAGE_FLAG_VALID);
    }
    store(r, STORAGE_RECORD_TYPE_LIGHT, 5, T0 + 40 * S, 4, 0);   /* invalid */
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
         "mono_ns=%" PRIu64, T0);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=3 "
         "mono_ns=%" PRIu64, T0 + 20 * S);
    write_report(r);
    line_has("report=losses sensor=light ", " detected_gaps=2 "
             "detected_missing=4 possible_capture_restarts=1 ");
    assert(has("report=detected_gap sensor=light after_source_sequence=2 "
               "missing=2"));
    assert(has("report=detected_gap sensor=light after_source_sequence=0 "
               "missing=2"));
    line_has("report=readings sensor=light ", " attempts=unknown "
             "sample_lines=2 sample_seq_gaps=1 ");
    line_has("report=readings sensor=light ", " stored=5 stored_valid=4 "
             "stored_invalid=1 ");
    /* seq 3 at T0+20 does not match the stored seq 5 at T0+20 */
    line_has("report=readings sensor=light ", " matched=1 mismatched=1 ");
    line_has("report=finding code=detected_gap", " sensor=light count=2 "
             "missing=4");
    line_has("report=finding code=attempts_unknown", " sensor=light");
    soak_report_destroy(r);

    /* a run that starts at seq 2: its first attempt is not in the log */
    r = soak_report_create(10 * S, 60 * S);
    feed(r, SOAK_INPUT_SOIL, "LIVE sensor=soil event=hub_sink_open "
         "mono_ns=1");
    feed(r, SOAK_INPUT_SOIL, "LIVE sensor=soil event=sample seq=2 "
         "mono_ns=%" PRIu64, T0);
    write_report(r);
    line_has("report=readings sensor=soil ", " attempts=unknown "
             "sample_lines=1 sample_seq_gaps=1 ");
    soak_report_destroy(r);
}

/* test_hub_restart_recovery: a second hub run recovers the log, skipping
 * one damaged middle record; storage shows the bad record and a second
 * START. */
static void test_hub_restart_recovery(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=hub_start mono_ns=1");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_recovery mono_ns=1 "
         "result=OK valid_records=0 skipped_records=0 removed_bytes=0 "
         "next_sequence=1");
    store(r, STORAGE_RECORD_TYPE_START, 1, T0, 0, 0);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 2, T0 + 10 * S, 1,
          STORAGE_FLAG_VALID);
    soak_report_bad_record(r);                        /* sequence 3 */
    store(r, STORAGE_RECORD_TYPE_LIGHT, 4, T0 + 30 * S, 3,
          STORAGE_FLAG_VALID);
    /* the hub was killed (no exit line) and started again */
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=hub_start mono_ns=2");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_recovery mono_ns=%"
         PRIu64 " result=OK valid_records=3 skipped_records=1 "
         "removed_bytes=30 next_sequence=5", T0 + 40 * S);
    store(r, STORAGE_RECORD_TYPE_START, 5, T0 + 40 * S, 0, 0);
    /* the capture kept running while the hub was down: source 3 -> 6 is
     * a new baseline after the START (a possible gap), not a detected gap */
    store(r, STORAGE_RECORD_TYPE_LIGHT, 6, T0 + 50 * S, 6,
          STORAGE_FLAG_VALID);
    /* storage jumps from 6 to 9: a sequence break */
    store(r, STORAGE_RECORD_TYPE_LIGHT, 9, T0 + 60 * S, 7,
          STORAGE_FLAG_VALID);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=3 status=1");
    soak_report_store_file(r, "plant-0000000000000001.log", 6, 1, 5, 0);
    write_report(r);
    line_has("report=inputs input=store ", " file=plant-0000000000000001.log"
             " status=ok records=6 bad=1 tail_bytes=5");
    /* decoded: START 1, light 2, 4, 6, 9, START 5; 3 is the bad one */
    line_has("report=storage ", " files=1 records=6 bad=1 tail_bytes=5 "
             "sequence_breaks=1 start_records=2 light_records=4 ");
    line_has("report=recovery ", " events=2 not_ok=0 last_skipped_records=1 "
             "store_bad_records=1 skipped_match=yes removed_bytes_total=30");
    assert(has("report=recovery_event mono_ns=1040000000000 result=OK "
               "valid_records=3 skipped_records=1 removed_bytes=30 "
               "next_sequence=5"));
    line_has("report=runs program=hub ", " starts=2 exits=1 exit_nonzero=1 "
             "no_exit=1");
    assert(has("report=exit program=hub mono_ns=3 status=1"));
    /* source 3 -> 6 across the START: no detected gap, one hub restart;
     * 1 -> 3 before it: one detected gap of 1 (the damaged record) */
    line_has("report=losses sensor=light ", " detected_gaps=1 "
             "detected_missing=1 possible_capture_restarts=0 "
             "possible_hub_restarts=1 ");
    line_has("report=finding code=recovery_skipped", " skipped_records=1");
    assert(has("report=finding code=store_bad_records count=1"));
    assert(has("report=finding code=store_sequence_breaks count=1"));
    assert(has("report=finding code=store_tail_bytes count=5"));
    assert(has("report=finding code=hub_exit_nonzero count=1"));
    assert(has("report=finding code=run_without_exit program=hub count=1"));
    soak_report_destroy(r);

    /* a refused recovery, and skipped records that do not match */
    r = soak_report_create(10 * S, 60 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_recovery mono_ns=1 "
         "result=OUT_OF_PLACE valid_records=none skipped_records=none "
         "removed_bytes=0 next_sequence=none");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_recovery mono_ns=2 "
         "result=OK valid_records=2 skipped_records=2 removed_bytes=0 "
         "next_sequence=3");
    write_report(r);
    line_has("report=recovery ", " events=2 not_ok=1 last_skipped_records=2 "
             "store_bad_records=0 skipped_match=no ");
    assert(has("report=recovery_event mono_ns=1 result=OUT_OF_PLACE "
               "valid_records=none skipped_records=none removed_bytes=0 "
               "next_sequence=none"));
    assert(has("report=finding code=recovery_refused count=1"));
    assert(has("report=finding code=recovery_mismatch"));
    soak_report_destroy(r);
}

/* test_reboot: a changed boot ID makes the run interrupted and the times
 * unusable: no time gaps or latency. */
static void test_reboot(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    clean_run(r, "LIVE");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=stop mono_ns=5 "
         "reason=signal boot_id=b1 boot_changed=1 realtime_ns=1");
    write_report(r);
    line_has("report=run ", " boot_changed=1 ");
    line_has("report=run ", " uninterrupted=no");
    line_has("report=latency sensor=light ", " status=unknown reason=boot");
    line_has("report=losses sensor=light ", " time_gaps=unknown "
             "time_gap_missing_estimate=unknown unknown_start_ns=unknown "
             "unknown_end_ns=unknown");
    assert(has("report=finding code=reboot"));
    assert(has("report=finding code=latency_unknown sensor=light "
               "reason=boot"));
    soak_report_destroy(r);

    /* a capture run that logged no boot ID: unknown, not a reboot */
    r = soak_report_create(10 * S, 60 * S);
    clean_run(r, "LIVE");
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=2 boot_id=none");
    write_report(r);
    line_has("report=run ", " capture_boot=unknown uninterrupted=unknown");
    line_has("report=latency sensor=light ", " status=unknown "
             "reason=boot_id_missing");
    line_has("report=latency sensor=soil ", " status=ok ");
    assert(!has("code=reboot"));
    soak_report_destroy(r);

    /* a hub whose only boot ID is not the recorder's */
    r = soak_report_create(10 * S, 60 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start mono_ns=1 "
         "boot_id=b0 realtime_ns=1 interval_ns=60000000000");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
         "boot_id=b9");
    write_report(r);
    line_has("report=run ", " hub_boot=differs ");
    assert(has("report=finding code=reboot"));
    soak_report_destroy(r);

    /* a hub log without its start lines, where one run could not read
     * its boot ID: unknown, not a match */
    r = soak_report_create(10 * S, 60 * S);
    same_boot(r);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=2 "
         "boot_id=none boot_id_errno=2");
    soak_report_store_file(r, "plant-0000000000000001.log", 0, 0, 0, 0);
    write_report(r);
    line_has("report=run ", " hub_boot=unknown ");
    line_has("report=latency sensor=light ", " status=unknown "
             "reason=boot_id_missing");
    assert(!has("code=reboot"));
    soak_report_destroy(r);

    /* a hub on another boot is a mismatch too */
    r = soak_report_create(10 * S, 60 * S);
    clean_run(r, "LIVE");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
         "boot_id=zz");
    write_report(r);
    line_has("report=run ", " hub_boot=differs ");
    line_has("report=run ", " uninterrupted=no");
    soak_report_destroy(r);
}

/* test_recorder_gaps: a 200 s spacing (over 90 s), late lines, errors,
 * unknown samples and invalid counters. */
static void test_recorder_gaps(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start mono_ns=%"
         PRIu64 " boot_id=b0 realtime_ns=1 interval_ns=60000000000", T0);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=1 hub=present", T0);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=late mono_ns=%"
         PRIu64 " sample=1 missed_samples=2", T0 + 200 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=2 hub=unknown light=unknown soil=unknown "
         "supervisor=unknown scan_errors=1 scan_errno=24", T0 + 200 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=log_error "
         "mono_ns=1 sample=2 source=hub file=f op=open errno=2");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=log_truncated "
         "mono_ns=1 sample=2 source=hub");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=wait_error "
         "mono_ns=1 sample=2 errno=22");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=counters "
         "mono_ns=1 sample=2 source=light runs=2 unexpected_resets=1 "
         "duplicate_samples=0 valid=0");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=events mono_ns=1 "
         "sample=2 source=light lines=4 live=3 simulated=0 unlabeled=1");
    /* 100 s: over 1.5 intervals (90 s), a second gap */
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=3 hub=present", T0 + 300 * S);
    /* 89 s: under 1.5 intervals, not a gap */
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=%"
         PRIu64 " sample=4 hub=present", T0 + 389 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=stop mono_ns=%"
         PRIu64 " reason=error boot_id=b0 boot_changed=0 realtime_ns=1",
         T0 + 389 * S);
    write_report(r);
    /* 389 s / 60 s = 6, + 1 = 7 expected; no final sample */
    line_has("report=recorder ", " samples=4 expected_samples=7 "
             "interval_ns=60000000000 max_spacing_ns=200000000000 "
             "spacing_gaps=2 late_lines=1 missed_samples=2 "
             "scan_error_samples=1 log_errors=1 log_truncations=1 "
             "recorder_errors=1 final_sample=no");
    assert(has("report=recorder_gap from_mono_ns=1000000000000 "
               "to_mono_ns=1200000000000 spacing_ns=200000000000"));
    line_has("report=process role=hub ", " present=3 missing=0 duplicate=0 "
             "zombie=0 stopped=0 unknown=1 ");
    line_has("report=counts source=light ", " counters_valid=0 "
             "unexpected_resets=1 duplicate_samples=0 unlabeled_lines=1");
    line_has("report=run ", " stop_reason=error ");
    assert(has("report=recorder_gap from_mono_ns=1200000000000 "
               "to_mono_ns=1300000000000 spacing_ns=100000000000"));
    assert(count_of("report=recorder_gap ") == 2);
    assert(has("report=finding code=recorder_gap count=2"));
    assert(has("report=finding code=recorder_errors count=1"));
    assert(has("report=finding code=counters_invalid source=light"));
    assert(has("report=finding code=unknown_samples count=1"));
    soak_report_destroy(r);
}

/* test_unreadable_and_odd_values: none values are counted, never used;
 * duplicates and zombies are counted; a sample with no time is no_time. */
static void test_unreadable_and_odd_values(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample mono_ns=1 "
         "sample=1 hub=duplicate light=zombie soil=stopped "
         "supervisor=present");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=proc mono_ns=1 "
         "sample=1 role=hub pid=10 duplicate=1 start_ticks=100 state=S "
         "cpu_ms=5 cpu_pct_x100=none cpu_pct_reason=duplicate rss_kb=none "
         "rss_errno=2 hwm_kb=none hwm_errno=2 fds=none fds_errno=13 "
         "restarts=0");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=proc mono_ns=1 "
         "sample=1 role=light pid=11 start_ticks=none state=none "
         "cpu_ms=none stat_errno=2 cpu_pct_x100=none "
         "cpu_pct_reason=stat_failed rss_kb=7 hwm_kb=7 fds=1 restarts=0");
    same_boot(r);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
         "mono_ns=none mono_errno=22");
    store(r, STORAGE_RECORD_TYPE_LIGHT, 1, 0, 1, STORAGE_FLAG_VALID |
          STORAGE_FLAG_TIME_UNAVAILABLE);
    write_report(r);
    line_has("report=process role=hub ", " present=0 missing=0 duplicate=1 ");
    line_has("report=process role=light ", " zombie=1 ");
    line_has("report=process role=soil ", " stopped=1 ");
    line_has("report=process role=supervisor ", " present=1 ");
    line_has("report=instance role=hub ", " cpu_ms_first=5 cpu_ms_last=5 "
             "cpu_pct_x100_min=none cpu_pct_x100_mean=none "
             "cpu_pct_x100_max=none cpu_pct_samples=0 rss_kb_first=none "
             "rss_kb_min=none rss_kb_max=none rss_kb_last=none "
             "hwm_kb_max=none fds_first=none fds_max=none fds_last=none "
             "unreadable_values=3");
    line_has("report=process role=light ", " instances=0 ");
    line_has("report=process role=light ", " unreadable_proc_lines=1");
    line_has("report=readings sensor=light ", " matched=0 mismatched=0 "
             "sampled_not_stored=0 lost=0 unknown=0 stored_without_sample=0 "
             "sample_no_time=1 stored_no_time=1 ");
    line_has("report=latency sensor=light ", " measured=0 no_time=1 "
             "no_sync=0 min_ns=none ");
    soak_report_destroy(r);
}

/* test_latency_sync_choice: the earliest covering sync at or after the
 * reading counts, whatever order the sync lines came in; a sync whose
 * range misses the record is skipped; a record no sync covers is
 * no_sync. */
static void test_latency_sync_choice(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    same_boot(r);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 1, T0, 1, STORAGE_FLAG_VALID);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 2, T0 + 10 * S, 2,
          STORAGE_FLAG_VALID);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 3, T0 + 20 * S, 3,
          STORAGE_FLAG_VALID);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=2 records=2 reason=age",
         T0 + 30 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=5 last_sequence=9 records=5 reason=age",
         T0 + 12 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=1 records=1 reason=age",
         T0 + 2 * S);
    write_report(r);
    /* seq 1: 2 s (not 30); seq 2: the 12 s sync misses it, so 30-10 = 20 s;
     * seq 3: no sync covers it. min 2, nearest-rank p50 of 2 is the 1st */
    line_has("report=latency sensor=light ", " measured=2 no_time=0 "
             "no_sync=1 min_ns=2000000000 p50_ns=2000000000 "
             "p95_ns=20000000000 max_ns=20000000000 mean_ns=11000000000");
    soak_report_destroy(r);
}

/* test_time_gap_limit: light readings 18 s apart are a gap (over 15 s)
 * of round(18/10) - 1 = 1 reading; 14 s apart is not. */
static void test_time_gap_limit(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    same_boot(r);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 1, T0, 1, STORAGE_FLAG_VALID);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 2, T0 + 18 * S, 2,
          STORAGE_FLAG_VALID);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 3, T0 + 32 * S, 3,
          STORAGE_FLAG_VALID);
    write_report(r);
    line_has("report=losses sensor=light ", " time_gaps=1 "
             "time_gap_missing_estimate=1 ");
    assert(has("report=time_gap sensor=light from_mono_ns=1000000000000 "
               "to_mono_ns=1018000000000 gap_ns=18000000000 "
               "missing_estimate=1"));
    soak_report_destroy(r);
}

/* test_latency_ranks: 20 records with latencies 1..20 s; a sync at
 * exactly a record's time counts (0 s). Nearest rank: p50 is the 10th
 * value, p95 the 19th. */
static void test_latency_ranks(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);
    uint64_t i;

    same_boot(r);
    for (i = 1; i <= 20; i++) {
        uint64_t m = T0 + i * 100 * S;

        store(r, STORAGE_RECORD_TYPE_LIGHT, i, m, (uint32_t)i,
              STORAGE_FLAG_VALID);
        feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%"
             PRIu64 " first_sequence=%" PRIu64 " last_sequence=%" PRIu64
             " records=1 reason=age", m + i * S, i, i);
    }
    store(r, STORAGE_RECORD_TYPE_SOIL, 21, T0 + 5000 * S, 1,
          STORAGE_FLAG_VALID);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=21 last_sequence=21 records=1 reason=age",
         T0 + 5000 * S);
    feed(r, SOAK_INPUT_SOIL, "LIVE sensor=soil event=hub_sink_open "
         "mono_ns=1 boot_id=b0");
    write_report(r);
    /* mean (1+...+20)/20 = 10.5 s */
    line_has("report=latency sensor=light ", " measured=20 no_time=0 "
             "no_sync=0 min_ns=1000000000 p50_ns=10000000000 "
             "p95_ns=19000000000 max_ns=20000000000 mean_ns=10500000000");
    line_has("report=latency sensor=soil ", " measured=1 no_time=0 "
             "no_sync=0 min_ns=0 ");
    soak_report_destroy(r);
}

/* test_refused_hub_start: a second hub refused before it logs its boot ID
 * (a held lock) never opens storage, so the times stay usable; the
 * refused start is its own finding. */
static void test_refused_hub_start(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    clean_run(r, "LIVE");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=hub_start mono_ns=%" PRIu64
         " dir=d mode=LIVE", T0 + 100 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=lock_busy mono_ns=%" PRIu64,
         T0 + 100 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=%" PRIu64
         " status=1", T0 + 100 * S);
    write_report(r);
    line_has("report=run ", " hub_boot=match ");
    line_has("report=run ", " uninterrupted=yes");
    line_has("report=latency sensor=light ", " status=ok measured=30 ");
    line_has("report=readings sensor=light ", " planned=31 ");
    assert(has("report=finding code=hub_start_without_boot_id count=1"));
    assert(has("report=finding code=hub_exit_nonzero count=1"));
    assert(!has("code=reboot"));
    soak_report_destroy(r);
}

/* test_missing_inputs: no storage at all, or a capture log missing,
 * makes the join unknown instead of inventing lost or extra readings. */
static void test_missing_inputs(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    /* samples, a sync and a clean hub exit, but no storage given */
    same_boot(r);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
         "mono_ns=%" PRIu64, T0);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=1 records=1 reason=age",
         T0 + 5 * S);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=%" PRIu64
         " status=0", T0 + 6 * S);
    write_report(r);
    line_has("report=readings sensor=light ", " stored=unknown ");
    line_has("report=readings sensor=light ", " lost=unknown ");
    line_has("report=losses sensor=light ", " detected_gaps=unknown "
             "detected_missing=unknown possible_capture_restarts=unknown "
             "possible_hub_restarts=unknown ");
    line_has("report=losses sensor=light ", " time_gaps=unknown ");
    line_has("report=latency sensor=light ", " status=unknown "
             "reason=no_store");
    assert(has("report=finding code=no_store"));
    assert(!has("code=readings_lost"));
    soak_report_destroy(r);

    /* storage, but no soil capture log: no stored_without_sample */
    r = soak_report_create(10 * S, 60 * S);
    store(r, STORAGE_RECORD_TYPE_SOIL, 1, T0, 1, STORAGE_FLAG_VALID);
    store(r, STORAGE_RECORD_TYPE_SOIL, 2, T0 + 60 * S, 2, STORAGE_FLAG_VALID);
    write_report(r);
    line_has("report=readings sensor=soil ", " attempts=unknown ");
    line_has("report=readings sensor=soil ", " stored=2 stored_valid=2 "
             "stored_invalid=0 matched=unknown mismatched=unknown "
             "sampled_not_stored=unknown lost=unknown unknown=unknown "
             "stored_without_sample=unknown ");
    assert(!has("code=stored_without_sample"));
    assert(!has("code=no_store"));
    soak_report_destroy(r);
}

/* test_restart_at_run_boundary: the capture restarts and its new run's
 * first saved number (6) is above the old run's last (3): the logged
 * hub_sink_open between them makes it a restart with 5 readings missing
 * from the new run, not a gap of 2 inside one run. */
static void test_restart_at_run_boundary(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);
    static const uint32_t src[] = { 1, 2, 3, 6 };
    size_t i;

    same_boot(r);                        /* run 1 opens at mono 1 */
    for (i = 0; i < 4; i++) {
        store(r, STORAGE_RECORD_TYPE_LIGHT, i + 1, T0 + i * 10 * S, src[i],
              STORAGE_FLAG_VALID);
    }
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=exit result=STOPPED "
         "mono_ns=%" PRIu64, T0 + 21 * S);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=%" PRIu64 " boot_id=b0", T0 + 25 * S);
    write_report(r);
    line_has("report=losses sensor=light ", " detected_gaps=1 "
             "detected_missing=5 possible_capture_restarts=1 ");
    assert(has("report=detected_gap sensor=light after_source_sequence=0 "
               "missing=5"));
    soak_report_destroy(r);

    /* a run that opens at the very time of its first stored reading
     * owns that reading: no restart between it and the next */
    r = soak_report_create(10 * S, 60 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start mono_ns=1 "
         "boot_id=b0 realtime_ns=1 interval_ns=60000000000");
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
         "boot_id=b0");
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=%" PRIu64 " boot_id=b0", T0);
    for (i = 0; i < 3; i++) {
        store(r, STORAGE_RECORD_TYPE_LIGHT, i + 1, T0 + i * 10 * S,
              (uint32_t)(i + 1), STORAGE_FLAG_VALID);
    }
    write_report(r);
    line_has("report=losses sensor=light ", " detected_gaps=0 "
             "detected_missing=0 possible_capture_restarts=0 ");
    soak_report_destroy(r);

    /* a restart with nothing stored between its runs still counts */
    r = soak_report_create(10 * S, 60 * S);
    same_boot(r);
    store(r, STORAGE_RECORD_TYPE_LIGHT, 1, T0, 1, STORAGE_FLAG_VALID);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=%" PRIu64 " boot_id=b0", T0 + 5 * S);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=%" PRIu64 " boot_id=b0", T0 + 6 * S);
    write_report(r);
    /* three runs logged: two restarts */
    line_has("report=losses sensor=light ", " detected_gaps=0 "
             "detected_missing=0 possible_capture_restarts=2 ");
    soak_report_destroy(r);
}

/* test_odd_lines: an unreadable seq is one gap, not two; a process line
 * with no time shows none, never 0. */
static void test_odd_lines(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);

    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
         "mono_ns=1");
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=1 "
         "mono_ns=%" PRIu64, T0);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=x "
         "mono_ns=%" PRIu64, T0 + 10 * S);
    feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=3 "
         "mono_ns=%" PRIu64, T0 + 20 * S);
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=proc "
         "mono_ns=none sample=1 role=hub pid=10 start_ticks=100 state=S "
         "cpu_ms=1 rss_kb=1 hwm_kb=1 fds=1 restarts=0");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample "
         "mono_ns=none sample=1 hub=missing");
    feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=sample "
         "mono_ns=none sample=2 hub=present");
    write_report(r);
    line_has("report=readings sensor=light ", " sample_lines=3 "
             "sample_seq_gaps=1 ");
    line_has("report=instance role=hub ", " first_mono_ns=none "
             "last_mono_ns=none samples=1 ");
    line_has("report=missing_period role=hub ", " from_mono_ns=none "
             "to_mono_ns=none samples=1");
    soak_report_destroy(r);
}

/* test_planned_48h: a window of exactly 48 hours plans 172800 / 10 =
 * 17,280 light and 172800 / 60 = 2,880 soil readings (docs/design.md);
 * one nanosecond more starts one more slot of each. */
static void test_planned_48h(void)
{
    uint64_t extra_ns;

    for (extra_ns = 0; extra_ns <= 1; extra_ns++) {
        soak_report *r = soak_report_create(10 * S, 60 * S);

        feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=start "
             "mono_ns=%" PRIu64 " boot_id=b0 realtime_ns=1 "
             "interval_ns=60000000000", T0);
        feed(r, SOAK_INPUT_RECORDER, "LIVE proc=recorder event=stop "
             "mono_ns=%" PRIu64 " reason=signal boot_id=b0 boot_changed=0 "
             "realtime_ns=1", T0 + 172800 * S + extra_ns);
        feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=boot_id mono_ns=1 "
             "boot_id=b0");
        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=hub_sink_open "
             "mono_ns=1 boot_id=b0");
        feed(r, SOAK_INPUT_SOIL, "LIVE sensor=soil event=hub_sink_open "
             "mono_ns=1 boot_id=b0");
        write_report(r);
        if (extra_ns == 0) {
            line_has("report=readings sensor=light ", " planned=17280 ");
            line_has("report=readings sensor=soil ", " planned=2880 ");
        } else {
            line_has("report=readings sensor=light ", " planned=17281 ");
            line_has("report=readings sensor=soil ", " planned=2881 ");
        }
        soak_report_destroy(r);
    }
}

/* test_list_cap: 60 lost readings: 50 listed, all 60 counted. */
static void test_list_cap(void)
{
    soak_report *r = soak_report_create(10 * S, 60 * S);
    uint64_t i;

    same_boot(r);
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=store_sync mono_ns=%" PRIu64
         " first_sequence=1 last_sequence=1 records=1 reason=age",
         T0 + 1000 * S);
    for (i = 1; i <= 60; i++) {
        feed(r, SOAK_INPUT_LIGHT, "LIVE sensor=light event=sample seq=%"
             PRIu64 " mono_ns=%" PRIu64, i, T0 + i * 10 * S);
    }
    feed(r, SOAK_INPUT_HUB, "LIVE proc=hub event=exit mono_ns=%" PRIu64
         " status=0", T0 + 1001 * S);
    /* an empty storage file was read: none of the 60 was stored */
    soak_report_store_file(r, "plant-0000000000000001.log", 0, 0, 0, 0);
    write_report(r);
    line_has("report=readings sensor=light ", " sampled_not_stored=60 "
             "lost=60 ");
    assert(count_of("report=not_stored ") == SOAK_REPORT_LIST_MAX);
    assert(has("report=not_stored sensor=light source_sequence=50 "));
    assert(!has("report=not_stored sensor=light source_sequence=51 "));
    soak_report_destroy(r);
}

/* test_kv: the shared key=value reader. */
static void test_kv(void)
{
    const char *l = "LIVE proc=hub event=store_sync mono_ns=12 x=none "
                    "first_sequence=3 dir=a/b";
    size_t n = strlen(l);
    char name[SOAK_KV_EVENT_CAP];
    char buf[4];
    uint64_t v = 9;

    assert(soak_kv_u64(l, n, "mono_ns", &v) == SOAK_KV_OK && v == 12);
    assert(soak_kv_u64(l, n, "x", &v) == SOAK_KV_INVALID);
    assert(soak_kv_u64(l, n, "sequence", &v) == SOAK_KV_ABSENT);
    assert(soak_kv_u64(l, n, "first_sequence", &v) == SOAK_KV_OK && v == 3);
    assert(soak_kv_is(l, n, "dir", "a/b"));
    assert(!soak_kv_is(l, n, "dir", "a"));
    assert(soak_kv_copy(l, n, "dir", buf, sizeof buf) && strcmp(buf, "a/b")
           == 0);
    assert(soak_kv_copy(l, n, "event", buf, sizeof buf) &&
           strcmp(buf, "sto") == 0);
    assert(soak_kv_event(l, n, name) && strcmp(name, "store_sync") == 0);
    assert(soak_kv_label_of(l, n) == SOAK_KV_LABEL_LIVE);
    assert(soak_kv_label_of("SIMULATED x", 11) == SOAK_KV_LABEL_SIMULATED);
    assert(soak_kv_label_of("LIVEX", 5) == SOAK_KV_LABEL_NONE);
    /* the length is respected: "mono_ns=12" cut to "mono_ns=1" */
    assert(soak_kv_u64("mono_ns=12", 9, "mono_ns", &v) == SOAK_KV_OK &&
           v == 1);
    assert(soak_kv_u64("a=99999999999999999999999", 25, "a", &v) ==
           SOAK_KV_INVALID);
    {
        const char *val = NULL;
        size_t val_len = 9;

        assert(soak_kv_find("x a=", 4, "a", &val, &val_len) && val_len == 0);
        assert(soak_kv_is("x a=", 4, "a", ""));
        assert(!soak_kv_find("x a", 3, "a", &val, &val_len));
    }
}

/* test_create_args: zero intervals are refused. */
static void test_create_args(void)
{
    errno = 0;
    assert(soak_report_create(0, S) == NULL && errno == EINVAL);
    assert(soak_report_create(S, 0) == NULL && errno == EINVAL);
    soak_report_destroy(NULL);
}

/* ---- the file layer ---- */

static char temp_dir[PATH_CAP];

/* path_in: temp_dir/name. */
static void path_in(char *out, const char *name)
{
    int n = snprintf(out, PATH_CAP, "%s/%s", temp_dir, name);

    assert(n > 0 && n < PATH_CAP);
}

/* write_bytes: replace a file. */
static void write_bytes(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");

    assert(f != NULL);
    assert(fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

/* open_fds: how many fds this process has open. */
static int open_fds(void)
{
    int fd;
    int n = 0;

    for (fd = 0; fd < FD_SCAN_MAX; fd++) {
        if (fcntl(fd, F_GETFD) != -1) {
            n++;
        }
    }
    return n;
}

/* test_io: real files: a log without a final newline, a storage file with
 * a damaged record and tail bytes, a missing file, and a failed output. */
static void test_io(void)
{
    char log_path[PATH_CAP];
    char store_path[PATH_CAP];
    char missing[PATH_CAP];
    uint8_t bytes[4 * STORAGE_RECORD_SIZE_BYTES + 5];
    storage_record rec;
    soak_report *r;
    FILE *ro;
    int fds = open_fds();

    {
        const char *base = getenv("TMPDIR");
        int n;

        if (base == NULL || base[0] == '\0') {
            base = "/tmp";
        }
        n = snprintf(temp_dir, sizeof temp_dir, "%s/soak-report.XXXXXX",
                     base);
        assert(n > 0 && n < (int)sizeof temp_dir);
        assert(mkdtemp(temp_dir) != NULL);
    }
    path_in(log_path, "light.log");
    path_in(store_path, "plant-0000000000000001.log");
    path_in(missing, "soil.log");
    {
        /* the last field of a line is read without its newline; the
         * last line has no newline at all */
        const char *text = "LIVE sensor=light event=hub_sink_open "
                           "mono_ns=1\nLIVE sensor=light event=sample seq=1 "
                           "mono_ns=1000000000000\nLIVE sensor=light "
                           "event=sample seq=2 mono_ns=1010000000000";

        write_bytes(log_path, text, strlen(text));
    }
    memset(&rec, 0, sizeof rec);
    rec.record_type = STORAGE_RECORD_TYPE_START;
    rec.sequence = 1;
    assert(storage_record_encode(&rec, bytes) == STORAGE_RECORD_OK);
    rec.record_type = STORAGE_RECORD_TYPE_LIGHT;
    rec.sequence = 2;
    rec.monotonic_ns = T0;
    rec.source_sequence = 1;
    rec.flags = STORAGE_FLAG_VALID;
    assert(storage_record_encode(&rec, bytes + STORAGE_RECORD_SIZE_BYTES) ==
           STORAGE_RECORD_OK);
    memcpy(bytes + 2 * STORAGE_RECORD_SIZE_BYTES, bytes, 48);
    bytes[2 * STORAGE_RECORD_SIZE_BYTES + 10] ^= 0xff;    /* bad CRC */
    rec.record_type = 9;                 /* decodes, but an unknown type */
    rec.sequence = 4;
    assert(storage_record_encode(&rec, bytes + 3 * STORAGE_RECORD_SIZE_BYTES)
           == STORAGE_RECORD_OK);
    memset(bytes + 4 * STORAGE_RECORD_SIZE_BYTES, 0xab, 5);
    write_bytes(store_path, bytes, sizeof bytes);

    r = soak_report_create(10 * S, 60 * S);
    assert(r != NULL);
    assert(soak_report_read_log(r, SOAK_INPUT_LIGHT, log_path) == 0);
    assert(soak_report_read_store(r, store_path) == 0);
    assert(soak_report_read_log(r, SOAK_INPUT_SOIL, missing) == ENOENT);
    assert(soak_report_read_store(r, missing) == ENOENT);
    assert(soak_report_input_failed(r));
    write_report(r);
    line_has("report=inputs input=light ", " status=ok lines=3 live=3 ");
    line_has("report=inputs input=soil ", " status=error errno=2");
    line_has("report=inputs input=store file=", " status=ok records=2 bad=2 "
             "tail_bytes=5");
    line_has("report=inputs input=recorder ", " status=not_given");
    line_has("report=storage ", " files=2 records=2 bad=2 tail_bytes=5 ");
    line_has("report=readings sensor=light ", " sample_lines=2 ");
    /* one storage file could not be read: what it held is unknown, so
     * the join, the losses and latency are unknown, never 0 */
    line_has("report=readings sensor=light ", " stored=unknown ");
    line_has("report=readings sensor=light ", " matched=unknown "
             "mismatched=unknown sampled_not_stored=unknown lost=unknown ");
    line_has("report=losses sensor=light ", " detected_gaps=unknown ");
    line_has("report=latency sensor=light ", " status=unknown "
             "reason=no_store");
    assert(!has("code=readings_lost"));
    /* no hub log: the cross-check cannot be made */
    line_has("report=cross_check sensor=light ", " match=unknown");
    assert(!has("code=cross_check_mismatch"));
    assert(count_of("report=finding code=input_error ") == 2);

    ro = fopen(log_path, "r");           /* writes to it fail */
    assert(ro != NULL);
    assert(soak_report_write(r, ro) == EIO);
    assert(fclose(ro) == 0);
    soak_report_destroy(r);

    /* the same two good files alone: seq 1 at T0 is stored and matches;
     * seq 2 was not stored */
    r = soak_report_create(10 * S, 60 * S);
    assert(r != NULL);
    assert(soak_report_read_log(r, SOAK_INPUT_LIGHT, log_path) == 0);
    assert(soak_report_read_store(r, store_path) == 0);
    assert(!soak_report_input_failed(r));
    write_report(r);
    line_has("report=readings sensor=light ", " stored=1 stored_valid=1 "
             "stored_invalid=0 matched=1 mismatched=0 "
             "sampled_not_stored=1 ");
    line_has("report=readings sensor=light ", " sample_no_time=0 "
             "stored_no_time=0 ");
    soak_report_destroy(r);

    assert(unlink(log_path) == 0 && unlink(store_path) == 0);
    assert(rmdir(temp_dir) == 0);
    assert(open_fds() == fds);
}

/* without_inputs: text with every "report=inputs" line removed. */
static void without_inputs(const char *in, char *out, size_t cap)
{
    size_t n = 0;

    while (*in != '\0') {
        const char *nl = strchr(in, '\n');
        size_t len = nl != NULL ? (size_t)(nl - in) + 1 : strlen(in);

        if (strstr(in, " report=inputs ") == NULL ||
            strstr(in, " report=inputs ") > in + len) {
            assert(n + len < cap);
            memcpy(out + n, in, len);
            n += len;
        }
        in += len;
    }
    out[n] = '\0';
}

/*
 * test_advice_lines_ignored: the hub's advice lines (plant analysis) have
 * quoted notes with spaces. They must not change any section but the
 * input line counts. The advice lines are SIMULATED-format text in a
 * LIVE run, written here; no value is a measurement.
 */
static void test_advice_lines_ignored(void)
{
    static char plain[OUT_CAP];
    static char with_advice[OUT_CAP];
    soak_report *a = soak_report_create(10 * S, 60 * S);
    soak_report *b = soak_report_create(10 * S, 60 * S);
    unsigned k;

    assert(a != NULL && b != NULL);
    clean_run(a, "LIVE");
    without_inputs(write_report(a), plain, sizeof plain);

    clean_run(b, "LIVE");
    for (k = 0; k < 3; k++) {
        feed(b, SOAK_INPUT_HUB, "LIVE proc=hub event=advice mono_ns=%" PRIu64
             " trigger=timer advice=COLLECTING "
             "uncalibrated=light_target,soil_dry_threshold light_status=OK "
             "light=INSUFFICIENT_DATA light_mlx_hours_24h=0 "
             "light_coverage_pct_24h=0 light_mlx_hours_this_hour=4666 "
             "light_saturated_24h=0 "
             "light_days_judged=0 light_low_days=none "
             "light_last_wall_ns=1700000160000000000 light_clock_untrusted=0 "
             "light_ignored=0 soil_status=OK soil=AT_MOIST_REF "
             "soil_median_counts=850 soil_readings_used=3 soil_trend=UNKNOWN "
             "soil_trend_counts_per_hour=none "
             "soil_last_wall_ns=1700000160000000000 soil_clock_untrusted=0 "
             "soil_ignored=0 soil_air_ref_counts=322 "
             "soil_moist_ref_counts=850 light_note=\"Light readings cover "
             "under 80%% of the last 24 complete hours, so light is not "
             "judged yet.\" "
             "soil_note=\"Soil is at the moist reference, so no water is "
             "needed now. This is not a sign of overwatering.\" "
             "trend_note=\"\"", T0 + (60 * k + 1) * S);
    }
    feed(b, SOAK_INPUT_HUB, "LIVE proc=hub event=advice mono_ns=none "
         "trigger=close advice=none reason=clock_unavailable mono_errno=22");
    without_inputs(write_report(b), with_advice, sizeof with_advice);

    assert(strcmp(plain, with_advice) == 0);
    soak_report_destroy(a);
    soak_report_destroy(b);
}

/* main: run every test. */
int main(void)
{
    test_kv();
    test_create_args();
    test_clean_run();
    test_advice_lines_ignored();
    test_simulated_and_mixed();
    test_capture_killed();
    test_unknown_after_last_sync();
    test_hub_not_finished();
    test_detected_gaps();
    test_hub_restart_recovery();
    test_reboot();
    test_recorder_gaps();
    test_unreadable_and_odd_values();
    test_latency_sync_choice();
    test_time_gap_limit();
    test_latency_ranks();
    test_refused_hub_start();
    test_missing_inputs();
    test_restart_at_run_boundary();
    test_odd_lines();
    test_planned_48h();
    test_list_cap();
    test_io();
    puts("SIMULATED soak report tests passed (hand-built log lines and "
         "encoded records; no process, sensor or real soak)");
    return 0;
}
