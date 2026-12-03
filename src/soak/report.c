#include "soak/report.h"
#include "soak/kv.h"

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/*
 * The soak report: see soak/report.h for the output and docs/design.md
 * ("48-hour test records", "Finding missing readings", "Sample-to-storage
 * latency") for the rules. Lines and records are collected as they are fed;
 * soak_report_write analyzes them once and prints every section.
 */

#define SENSOR_COUNT 2          /* 0 light, 1 soil */
#define ROLE_COUNT 4            /* hub, light, soil, supervisor */
#define TEXT_CAP 64             /* boot IDs, results, statuses */

static const char *const role_names[ROLE_COUNT] = {
    "hub", "light", "soil", "supervisor"
};
static const char *const sensor_names[SENSOR_COUNT] = { "light", "soil" };
static const char *const input_names[SOAK_INPUT_COUNT] = {
    "recorder", "hub", "light", "soil"
};

/* The role statuses of a recorder sample line, in report order. */
enum {
    ST_PRESENT, ST_MISSING, ST_DUPLICATE, ST_ZOMBIE, ST_STOPPED, ST_UNKNOWN,
    ST_NOT_EXPECTED, ST_COUNT
};
static const char *const status_names[ST_COUNT] = {
    "present", "missing", "duplicate", "zombie", "stopped", "unknown",
    "not_expected"
};

/* ---- collected state ---- */

/* first/min/max/last/sum of a series of readable values. */
typedef struct series {
    uint64_t n;
    uint64_t first;
    uint64_t min;
    uint64_t max;
    uint64_t last;
    uint64_t sum;
} series;

typedef struct instance {
    uint64_t pid;
    uint64_t start_ticks;
    uint64_t first_mono;
    uint64_t last_mono;
    int have_mono;               /* first/last_mono are set */
    uint64_t samples;
    series cpu_ms;
    series cpu_pct;
    series rss;
    series hwm;
    series fds;
    uint64_t unreadable;
} instance;

typedef struct period {
    uint64_t from;
    uint64_t to;
    int have_from;
    int have_to;
    uint64_t samples;
    int open;
} period;

typedef struct role_state {
    uint64_t status[ST_COUNT];
    uint64_t restarts;
    instance inst[SOAK_REPORT_INSTANCE_MAX];
    size_t n_inst;
    uint64_t inst_not_listed;
    uint64_t unreadable_lines;
    uint64_t missing_periods;
    period periods[SOAK_REPORT_LIST_MAX];
    size_t n_periods;
    int in_missing;          /* the last listed period is still open */
} role_state;

typedef struct gap {
    uint64_t from;
    uint64_t to;
} gap;

typedef struct exit_line {
    uint64_t mono;
    int have_mono;
    char what[TEXT_CAP];     /* hub status or capture result */
} exit_line;

typedef struct program_runs {
    uint64_t starts;
    uint64_t exits;
    uint64_t bad_exits;      /* hub status != 0, capture result != STOPPED */
    exit_line list[SOAK_REPORT_LIST_MAX];
    size_t n_list;
} program_runs;

typedef struct recovery_event {
    uint64_t mono;
    int have_mono;
    char result[TEXT_CAP];
    char valid[TEXT_CAP];
    char skipped[TEXT_CAP];
    char removed[TEXT_CAP];
    char next[TEXT_CAP];
} recovery_event;

typedef struct sample {
    uint64_t mono;
    uint64_t seq;
    int have_mono;
} sample;

typedef struct rec_ent {
    uint64_t sequence;
    uint64_t mono;
    uint32_t src;
    int valid;
    int after_start;             /* the sensor's first record after a
                                    START other than the first: a baseline */
} rec_ent;

typedef struct sync_ent {
    uint64_t first;
    uint64_t last;
    uint64_t mono;
} sync_ent;

typedef struct detected {
    uint64_t after;
    uint64_t missing;
} detected;

typedef struct sensor_state {
    /* capture log */
    program_runs runs;
    uint64_t boot_lines;         /* hub_sink_open with the recorder's ID */
    uint64_t boot_differs;
    uint64_t boot_missing;       /* hub_sink_open without a boot ID */
    char boot_seen[TEXT_CAP];    /* the first boot ID in the log */
    uint64_t drops;
    uint64_t sample_lines;
    uint64_t seq_gaps;           /* skipped or unreadable seq in a run */
    int have_run_seq;
    uint64_t run_seq;
    sample *samples;
    size_t n_samples;
    size_t cap_samples;
    /* hub log */
    uint64_t accepted;
    uint64_t rejected;
    uint64_t possible_gap_lines;
    /* storage, in file order */
    rec_ent *recs;
    size_t n_recs;
    size_t cap_recs;
    uint64_t valid;
    uint64_t invalid;
    int baseline_next;           /* a START was just read */
    uint64_t *run_mono;          /* hub_sink_open times, log order */
    size_t n_run_mono;
    size_t cap_run_mono;
    /* found by find_gaps at write time */
    uint64_t detected_gaps;
    uint64_t detected_missing;
    detected det[SOAK_REPORT_LIST_MAX];
    size_t n_det;
    uint64_t capture_restarts;
} sensor_state;

typedef struct counts_line {
    int have;
    int valid;                   /* -1 unknown */
    uint64_t resets;
    int have_resets;
    uint64_t dups;
    int have_dups;
    uint64_t unlabeled;
    int have_unlabeled;
} counts_line;

typedef struct input_state {
    const char *path;
    int given;                   /* soak_report_log_file was called */
    int err;
    uint64_t lines;
    uint64_t live;
    uint64_t simulated;
    uint64_t unknown_label;      /* the recorder's UNKNOWN (not yet known) */
    uint64_t unlabeled;
} input_state;

typedef struct store_file {
    const char *path;
    uint64_t records;
    uint64_t bad;
    uint64_t tail;
    int err;
} store_file;

struct soak_report {
    uint64_t interval_ns[SENSOR_COUNT];
    input_state in[SOAK_INPUT_COUNT];

    /* recorder */
    int have_start;
    char boot[TEXT_CAP];
    int have_boot;
    uint64_t start_mono;
    char start_real[TEXT_CAP];
    uint64_t rec_interval;
    int have_rec_interval;
    int have_stop;
    uint64_t stop_mono;
    int have_stop_mono;
    char stop_real[TEXT_CAP];
    char stop_reason[TEXT_CAP];
    int boot_changed;            /* -1 unknown */
    uint64_t samples;
    int final_seen;
    int have_last_sample;
    uint64_t last_sample_mono;
    uint64_t max_spacing;
    int have_spacing;
    uint64_t spacing_gaps;
    gap gaps[SOAK_REPORT_LIST_MAX];
    size_t n_gaps;
    uint64_t late_lines;
    uint64_t missed_samples;
    uint64_t scan_error_samples;
    uint64_t unknown_samples;
    uint64_t log_errors;
    uint64_t log_truncations;
    uint64_t recorder_errors;
    role_state role[ROLE_COUNT];
    counts_line counts[SOAK_INPUT_COUNT];   /* hub, light, soil used */

    /* hub */
    program_runs hub_runs;
    uint64_t hub_boot_lines;
    uint64_t hub_boot_differs;
    uint64_t hub_boot_missing;
    char hub_boot_seen[TEXT_CAP];
    recovery_event recov[SOAK_REPORT_LIST_MAX];
    size_t n_recov;
    uint64_t recov_events;
    uint64_t recov_not_ok;
    int have_last_skipped;
    uint64_t last_skipped;
    uint64_t removed_total;
    sync_ent *syncs;
    size_t n_syncs;
    size_t cap_syncs;
    int have_last_sync;
    uint64_t last_sync_mono;

    /* captures and readings */
    sensor_state sensor[SENSOR_COUNT];
    uint64_t hub_store_opens;    /* hub runs that reached storage */

    /* storage */
    store_file *files;
    size_t n_files;
    size_t cap_files;
    int store_unlisted;          /* a file outcome could not be kept */
    int store_unlisted_err;      /* ... and it was an error */
    uint64_t records;
    uint64_t bad;
    uint64_t tail;
    uint64_t seq_breaks;
    int have_expect;
    uint64_t expect_seq;
    uint64_t start_records;
    uint64_t simulated_records;
    uint64_t live_records;
};

/* ---- small helpers ---- */

/* grow: room for one more element in a malloc'd array. 0 or ENOMEM. */
static int grow(void **items, size_t *cap, size_t n, size_t elem)
{
    size_t new_cap;
    void *p;

    if (n < *cap) {
        return 0;
    }
    new_cap = *cap == 0 ? 256 : *cap * 2;
    if (new_cap < *cap || new_cap > SIZE_MAX / elem) {
        return ENOMEM;
    }
    p = realloc(*items, new_cap * elem);
    if (p == NULL) {
        return ENOMEM;
    }
    *items = p;
    *cap = new_cap;
    return 0;
}

/* series_add: one readable value. */
static void series_add(series *s, uint64_t v)
{
    if (s->n == 0) {
        s->first = v;
        s->min = v;
        s->max = v;
    }
    if (v < s->min) {
        s->min = v;
    }
    if (v > s->max) {
        s->max = v;
    }
    s->last = v;
    s->sum += v;
    s->n++;
}

/* sensor_of_input: 0 light, 1 soil, -1 other. */
static int sensor_of_input(soak_report_input in)
{
    return in == SOAK_INPUT_LIGHT ? 0 : in == SOAK_INPUT_SOIL ? 1 : -1;
}

/* sensor_of_name: "light" 0, "soil" 1, else -1. */
static int sensor_of_name(const char *line, size_t len, const char *key)
{
    if (soak_kv_is(line, len, key, "light")) {
        return 0;
    }
    if (soak_kv_is(line, len, key, "soil")) {
        return 1;
    }
    return -1;
}

/* get_mono: the line's mono_ns, if a number. */
static int get_mono(const char *line, size_t len, uint64_t *mono)
{
    return soak_kv_u64(line, len, "mono_ns", mono) == SOAK_KV_OK;
}

/* copy_or_none: a value as text, "none" when absent. */
static void copy_or_none(const char *line, size_t len, const char *key,
                         char out[TEXT_CAP])
{
    if (!soak_kv_copy(line, len, key, out, TEXT_CAP)) {
        memcpy(out, "none", 5);
    }
}

/* ---- create and destroy ---- */

/* soak_report_create: see report.h. */
soak_report *soak_report_create(uint64_t light_interval_ns,
                                uint64_t soil_interval_ns)
{
    soak_report *r;

    if (light_interval_ns == 0 || soil_interval_ns == 0) {
        errno = EINVAL;
        return NULL;
    }
    r = calloc(1, sizeof *r);
    if (r == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    r->interval_ns[0] = light_interval_ns;
    r->interval_ns[1] = soil_interval_ns;
    r->boot_changed = -1;
    return r;
}

/* soak_report_destroy: see report.h. */
void soak_report_destroy(soak_report *r)
{
    int i;

    if (r == NULL) {
        return;
    }
    for (i = 0; i < SENSOR_COUNT; i++) {
        free(r->sensor[i].samples);
        free(r->sensor[i].recs);
        free(r->sensor[i].run_mono);
    }
    free(r->syncs);
    free(r->files);
    free(r);
}

/* ---- the recorder log ---- */

/* find_instance: the instance of a role, added if new (NULL: list full). */
static instance *find_instance(role_state *rs, uint64_t pid,
                               uint64_t start_ticks)
{
    size_t i;

    for (i = 0; i < rs->n_inst; i++) {
        if (rs->inst[i].pid == pid && rs->inst[i].start_ticks == start_ticks) {
            return &rs->inst[i];
        }
    }
    if (rs->n_inst == SOAK_REPORT_INSTANCE_MAX) {
        return NULL;
    }
    memset(&rs->inst[rs->n_inst], 0, sizeof rs->inst[0]);
    rs->inst[rs->n_inst].pid = pid;
    rs->inst[rs->n_inst].start_ticks = start_ticks;
    return &rs->inst[rs->n_inst++];
}

/* role_of_line: the role= of a recorder line, or -1. */
static int role_of_line(const char *line, size_t len)
{
    int i;

    for (i = 0; i < ROLE_COUNT; i++) {
        if (soak_kv_is(line, len, "role", role_names[i])) {
            return i;
        }
    }
    return -1;
}

/* proc_line: one process's values. */
static void proc_line(soak_report *r, const char *line, size_t len)
{
    static const char *const keys[] = { "rss_kb", "hwm_kb", "fds" };
    int role = role_of_line(line, len);
    role_state *rs;
    instance *in;
    uint64_t pid;
    uint64_t start;
    uint64_t v;
    uint64_t mono = 0;
    size_t i;

    if (role < 0) {
        return;
    }
    rs = &r->role[role];
    if (soak_kv_u64(line, len, "pid", &pid) != SOAK_KV_OK ||
        soak_kv_u64(line, len, "start_ticks", &start) != SOAK_KV_OK) {
        rs->unreadable_lines++;          /* cannot say which process */
        return;
    }
    in = find_instance(rs, pid, start);
    if (in == NULL) {
        rs->inst_not_listed++;
        return;
    }
    if (get_mono(line, len, &mono)) {
        if (!in->have_mono) {
            in->first_mono = mono;
        }
        in->last_mono = mono;
        in->have_mono = 1;
    }
    in->samples++;
    if (soak_kv_u64(line, len, "cpu_ms", &v) == SOAK_KV_OK) {
        series_add(&in->cpu_ms, v);
    } else {
        in->unreadable++;
    }
    if (soak_kv_u64(line, len, "cpu_pct_x100", &v) == SOAK_KV_OK) {
        series_add(&in->cpu_pct, v);
    }
    for (i = 0; i < 3; i++) {
        series *s = i == 0 ? &in->rss : i == 1 ? &in->hwm : &in->fds;

        if (soak_kv_u64(line, len, keys[i], &v) == SOAK_KV_OK) {
            series_add(s, v);
        } else {
            in->unreadable++;
        }
    }
}

/* role_status: the sample line's status for one role, or -1. */
static int role_status(const char *line, size_t len, const char *role)
{
    int st;

    for (st = 0; st < ST_COUNT; st++) {
        if (soak_kv_is(line, len, role, status_names[st])) {
            return st;
        }
    }
    return -1;
}

/* sample_line: the recorder heartbeat: statuses, spacing, scan errors. */
static void sample_line(soak_report *r, const char *line, size_t len)
{
    uint64_t mono = 0;
    uint64_t v;
    int have_mono = get_mono(line, len, &mono);
    int any_unknown = 0;
    int role;

    r->samples++;
    if (soak_kv_is(line, len, "final", "1")) {
        r->final_seen = 1;
    }
    /* scan_errors counts a failed /proc listing too (scan_errno) */
    if (soak_kv_u64(line, len, "scan_errors", &v) == SOAK_KV_OK && v > 0) {
        r->scan_error_samples++;
    }
    if (have_mono && r->have_last_sample && mono >= r->last_sample_mono) {
        uint64_t spacing = mono - r->last_sample_mono;

        if (!r->have_spacing || spacing > r->max_spacing) {
            r->max_spacing = spacing;
        }
        r->have_spacing = 1;
        if (r->have_rec_interval &&
            spacing > r->rec_interval + r->rec_interval / 2) {
            if (r->n_gaps < SOAK_REPORT_LIST_MAX) {
                r->gaps[r->n_gaps].from = r->last_sample_mono;
                r->gaps[r->n_gaps].to = mono;
                r->n_gaps++;
            }
            r->spacing_gaps++;
        }
    }
    if (have_mono) {
        r->have_last_sample = 1;
        r->last_sample_mono = mono;
    }
    for (role = 0; role < ROLE_COUNT; role++) {
        role_state *rs = &r->role[role];
        int st = role_status(line, len, role_names[role]);

        if (st < 0) {
            continue;
        }
        rs->status[st]++;
        any_unknown = any_unknown || st == ST_UNKNOWN;
        if (st == ST_MISSING) {
            if (!rs->in_missing) {
                rs->missing_periods++;
                if (rs->n_periods < SOAK_REPORT_LIST_MAX) {
                    period *p = &rs->periods[rs->n_periods++];

                    p->from = mono;
                    p->have_from = have_mono;
                    p->have_to = 0;
                    p->open = 1;
                    p->samples = 0;
                }
                rs->in_missing = 1;
            }
            if (rs->n_periods > 0 && rs->periods[rs->n_periods - 1].open) {
                rs->periods[rs->n_periods - 1].samples++;
            }
        } else if (st != ST_UNKNOWN && rs->in_missing) {
            if (rs->n_periods > 0 && rs->periods[rs->n_periods - 1].open) {
                rs->periods[rs->n_periods - 1].to = mono;
                rs->periods[rs->n_periods - 1].have_to = have_mono;
                rs->periods[rs->n_periods - 1].open = 0;
            }
            rs->in_missing = 0;
        }
    }
    if (any_unknown) {
        r->unknown_samples++;
    }
}

/* source_index: the recorder's source= as an input index, or -1. */
static int source_index(const char *line, size_t len)
{
    if (soak_kv_is(line, len, "source", "hub")) {
        return SOAK_INPUT_HUB;
    }
    if (soak_kv_is(line, len, "source", "light")) {
        return SOAK_INPUT_LIGHT;
    }
    if (soak_kv_is(line, len, "source", "soil")) {
        return SOAK_INPUT_SOIL;
    }
    return -1;
}

/* recorder_line: one line of the recorder's log. */
static void recorder_line(soak_report *r, const char *line, size_t len,
                          const char *event)
{
    uint64_t v;
    int src;

    if (strcmp(event, "start") == 0) {
        r->have_start = get_mono(line, len, &r->start_mono);
        r->have_boot = soak_kv_copy(line, len, "boot_id", r->boot,
                                    sizeof r->boot) &&
                       strcmp(r->boot, "none") != 0;
        copy_or_none(line, len, "realtime_ns", r->start_real);
        r->have_rec_interval =
            soak_kv_u64(line, len, "interval_ns", &r->rec_interval) ==
                SOAK_KV_OK && r->rec_interval > 0;
    } else if (strcmp(event, "stop") == 0) {
        char boot[TEXT_CAP];

        r->have_stop = 1;
        r->have_stop_mono = get_mono(line, len, &r->stop_mono);
        copy_or_none(line, len, "realtime_ns", r->stop_real);
        copy_or_none(line, len, "reason", r->stop_reason);
        r->boot_changed = soak_kv_is(line, len, "boot_changed", "0") ? 0
                          : soak_kv_is(line, len, "boot_changed", "1") ? 1
                                                                       : -1;
        if (r->have_boot && soak_kv_copy(line, len, "boot_id", boot,
                                         sizeof boot) &&
            strcmp(boot, "none") != 0 && strcmp(boot, r->boot) != 0) {
            r->boot_changed = 1;
        }
    } else if (strcmp(event, "sample") == 0) {
        sample_line(r, line, len);
    } else if (strcmp(event, "proc") == 0) {
        proc_line(r, line, len);
    } else if (strcmp(event, "restart") == 0) {
        int role = role_of_line(line, len);

        if (role >= 0) {
            r->role[role].restarts++;
        }
    } else if (strcmp(event, "late") == 0) {
        r->late_lines++;
        if (soak_kv_u64(line, len, "missed_samples", &v) == SOAK_KV_OK) {
            r->missed_samples += v;
        }
    } else if (strcmp(event, "log_error") == 0) {
        r->log_errors++;
    } else if (strcmp(event, "log_truncated") == 0) {
        r->log_truncations++;
    } else if (strcmp(event, "wait_error") == 0 ||
               strcmp(event, "clock_error") == 0) {
        r->recorder_errors++;
    } else if (strcmp(event, "counters") == 0 &&
               (src = source_index(line, len)) >= 0) {
        counts_line *c = &r->counts[src];

        c->have = 1;
        c->valid = soak_kv_is(line, len, "valid", "1") ? 1
                   : soak_kv_is(line, len, "valid", "0") ? 0 : -1;
        c->have_resets = soak_kv_u64(line, len, "unexpected_resets",
                                     &c->resets) == SOAK_KV_OK;
        c->have_dups = soak_kv_u64(line, len, "duplicate_samples",
                                   &c->dups) == SOAK_KV_OK;
    } else if (strcmp(event, "events") == 0 &&
               (src = source_index(line, len)) >= 0) {
        r->counts[src].have_unlabeled =
            soak_kv_u64(line, len, "unlabeled", &r->counts[src].unlabeled) ==
            SOAK_KV_OK;
    }
}

/* ---- the hub and capture logs ---- */

/* add_exit: one exit line of a program. */
static void add_exit(program_runs *p, const char *line, size_t len,
                     const char *key, const char *good)
{
    exit_line *e;
    char what[TEXT_CAP];

    copy_or_none(line, len, key, what);
    p->exits++;
    if (strcmp(what, good) != 0) {
        p->bad_exits++;
    }
    if (p->n_list < SOAK_REPORT_LIST_MAX) {
        e = &p->list[p->n_list++];
        e->have_mono = get_mono(line, len, &e->mono);
        memcpy(e->what, what, sizeof e->what);
    }
}

/* check_boot: count a boot_id value against the recorder's. An absent
 * or "none" boot ID is missing, not different. (The recorder's start line
 * comes first in time but may be read after the other logs, so a line
 * read before it is compared in soak_report_write instead: see
 * boot_state.) */
static void check_boot(const char *line, size_t len, char seen[TEXT_CAP],
                       uint64_t *lines, uint64_t *differs, uint64_t *missing)
{
    char boot[TEXT_CAP];

    if (!soak_kv_copy(line, len, "boot_id", boot, sizeof boot) ||
        strcmp(boot, "none") == 0) {
        (*missing)++;
        return;
    }
    if (*lines > 0 && strcmp(boot, seen) != 0) {
        (*differs)++;            /* two IDs within one log */
    }
    if (*lines == 0) {
        memcpy(seen, boot, TEXT_CAP);
    }
    (*lines)++;
}

/* hub_line: one line of the hub's log. */
static int hub_line(soak_report *r, const char *line, size_t len,
                    const char *event)
{
    int sensor;

    if (strcmp(event, "hub_start") == 0) {
        r->hub_runs.starts++;
    } else if (strcmp(event, "store_open") == 0) {
        r->hub_store_opens++;
    } else if (strcmp(event, "exit") == 0) {
        add_exit(&r->hub_runs, line, len, "status", "0");
    } else if (strcmp(event, "boot_id") == 0) {
        check_boot(line, len, r->hub_boot_seen, &r->hub_boot_lines,
                   &r->hub_boot_differs, &r->hub_boot_missing);
    } else if (strcmp(event, "store_recovery") == 0) {
        uint64_t v;

        r->recov_events++;
        if (!soak_kv_is(line, len, "result", "OK")) {
            r->recov_not_ok++;
        }
        if (soak_kv_u64(line, len, "skipped_records", &v) == SOAK_KV_OK) {
            r->have_last_skipped = 1;
            r->last_skipped = v;
        }
        if (soak_kv_u64(line, len, "removed_bytes", &v) == SOAK_KV_OK) {
            r->removed_total += v;
        }
        if (r->n_recov < SOAK_REPORT_LIST_MAX) {
            recovery_event *e = &r->recov[r->n_recov++];

            e->have_mono = get_mono(line, len, &e->mono);
            copy_or_none(line, len, "result", e->result);
            copy_or_none(line, len, "valid_records", e->valid);
            copy_or_none(line, len, "skipped_records", e->skipped);
            copy_or_none(line, len, "removed_bytes", e->removed);
            copy_or_none(line, len, "next_sequence", e->next);
        }
    } else if (strcmp(event, "store_sync") == 0) {
        sync_ent s;

        if (soak_kv_u64(line, len, "first_sequence", &s.first) ==
                SOAK_KV_OK &&
            soak_kv_u64(line, len, "last_sequence", &s.last) == SOAK_KV_OK &&
            get_mono(line, len, &s.mono)) {
            if (grow((void **)&r->syncs, &r->cap_syncs, r->n_syncs,
                     sizeof *r->syncs) != 0) {
                return ENOMEM;
            }
            r->syncs[r->n_syncs++] = s;
            if (!r->have_last_sync || s.mono > r->last_sync_mono) {
                r->last_sync_mono = s.mono;
            }
            r->have_last_sync = 1;
        }
    } else if ((strcmp(event, "accepted") == 0 ||
                strcmp(event, "rejected") == 0 ||
                strcmp(event, "possible_gap") == 0) &&
               (sensor = sensor_of_name(line, len, "sensor")) >= 0) {
        sensor_state *s = &r->sensor[sensor];

        if (event[0] == 'a') {
            s->accepted++;
        } else if (event[0] == 'r') {
            s->rejected++;
        } else {
            s->possible_gap_lines++;
        }
    }
    return 0;
}

/* capture_line: one line of a capture process's log. */
static int capture_line(soak_report *r, int sensor, const char *line,
                        size_t len, const char *event)
{
    sensor_state *s = &r->sensor[sensor];

    if (strcmp(event, "hub_sink_open") == 0) {
        uint64_t mono;

        s->runs.starts++;
        s->have_run_seq = 0;             /* seq starts again at 1 */
        if (get_mono(line, len, &mono)) {
            if (grow((void **)&s->run_mono, &s->cap_run_mono, s->n_run_mono,
                     sizeof *s->run_mono) != 0) {
                return ENOMEM;
            }
            s->run_mono[s->n_run_mono++] = mono;
        }
        check_boot(line, len, s->boot_seen, &s->boot_lines,
                   &s->boot_differs, &s->boot_missing);
    } else if (strcmp(event, "exit") == 0) {
        add_exit(&s->runs, line, len, "result", "STOPPED");
    } else if (strcmp(event, "hub_drop") == 0) {
        s->drops++;
    } else if (strcmp(event, "sample") == 0) {
        sample smp;

        s->sample_lines++;
        if (soak_kv_u64(line, len, "seq", &smp.seq) != SOAK_KV_OK) {
            s->seq_gaps++;               /* this attempt has no number */
            if (s->have_run_seq) {
                s->run_seq++;            /* so the next is not counted too */
            }
            return 0;
        }
        if (s->have_run_seq ? smp.seq != s->run_seq + 1 : smp.seq != 1) {
            s->seq_gaps++;
        }
        s->have_run_seq = 1;
        s->run_seq = smp.seq;
        smp.have_mono = get_mono(line, len, &smp.mono);
        if (grow((void **)&s->samples, &s->cap_samples, s->n_samples,
                 sizeof *s->samples) != 0) {
            return ENOMEM;
        }
        s->samples[s->n_samples++] = smp;
    }
    return 0;
}

/* ---- feeding ---- */

/* soak_report_log_file: see report.h. */
void soak_report_log_file(soak_report *r, soak_report_input in,
                          const char *path, int err)
{
    r->in[in].path = path;
    r->in[in].given = 1;
    r->in[in].err = err;
}

/* soak_report_line: see report.h. */
int soak_report_line(soak_report *r, soak_report_input in, const char *line,
                     size_t len)
{
    input_state *is = &r->in[in];
    char event[SOAK_KV_EVENT_CAP];
    int sensor;

    is->lines++;
    switch (soak_kv_label_of(line, len)) {
    case SOAK_KV_LABEL_LIVE: is->live++; break;
    case SOAK_KV_LABEL_SIMULATED: is->simulated++; break;
    case SOAK_KV_LABEL_NONE:
        /* the recorder writes UNKNOWN before it has read a label */
        if (len >= 8 && memcmp(line, "UNKNOWN ", 8) == 0) {
            is->unknown_label++;
        } else {
            is->unlabeled++;
        }
        break;
    }
    if (!soak_kv_event(line, len, event)) {
        return 0;
    }
    switch (in) {
    case SOAK_INPUT_RECORDER:
        recorder_line(r, line, len, event);
        return 0;
    case SOAK_INPUT_HUB:
        return hub_line(r, line, len, event);
    case SOAK_INPUT_LIGHT:
    case SOAK_INPUT_SOIL:
        sensor = sensor_of_input(in);
        return capture_line(r, sensor, line, len, event);
    case SOAK_INPUT_COUNT:
        break;
    }
    return 0;
}

/* soak_report_record: see report.h. */
int soak_report_record(soak_report *r, const storage_record *rec)
{
    int sensor = rec->record_type == STORAGE_RECORD_TYPE_LIGHT  ? 0
                 : rec->record_type == STORAGE_RECORD_TYPE_SOIL ? 1 : -1;
    int i;

    r->records++;
    if (rec->flags & STORAGE_FLAG_SIMULATED) {
        r->simulated_records++;
    } else {
        r->live_records++;
    }
    if (r->have_expect && rec->sequence != r->expect_seq) {
        r->seq_breaks++;
    }
    r->have_expect = 1;
    r->expect_seq = rec->sequence + 1;
    if (rec->record_type == STORAGE_RECORD_TYPE_START) {
        if (r->start_records > 0) {
            for (i = 0; i < SENSOR_COUNT; i++) {
                r->sensor[i].baseline_next = 1;   /* sets a new baseline */
            }
        }
        r->start_records++;
        return 0;
    }
    if (sensor < 0) {
        return 0;
    }
    {
        sensor_state *s = &r->sensor[sensor];
        rec_ent e;

        if (rec->flags & STORAGE_FLAG_VALID) {
            s->valid++;
        } else {
            s->invalid++;
        }
        e.sequence = rec->sequence;
        e.mono = rec->monotonic_ns;
        e.src = rec->source_sequence;
        e.valid = (rec->flags & STORAGE_FLAG_VALID) != 0;
        e.after_start = s->baseline_next;
        s->baseline_next = 0;
        if (grow((void **)&s->recs, &s->cap_recs, s->n_recs,
                 sizeof *s->recs) != 0) {
            return ENOMEM;
        }
        s->recs[s->n_recs++] = e;
    }
    return 0;
}

/* soak_report_bad_record: see report.h. */
void soak_report_bad_record(soak_report *r)
{
    r->bad++;
    if (r->have_expect) {
        r->expect_seq++;   /* assume it held the next number (storage-dump) */
    }
}

/* soak_report_store_file: see report.h. */
void soak_report_store_file(soak_report *r, const char *path,
                            uint64_t records, uint64_t bad,
                            uint64_t tail_bytes, int err)
{
    store_file *f;

    r->tail += tail_bytes;
    if (grow((void **)&r->files, &r->cap_files, r->n_files,
             sizeof *r->files) != 0) {
        r->store_unlisted = 1;   /* the totals above still count it */
        if (err != 0) {
            r->store_unlisted_err = 1;
        }
        return;
    }
    f = &r->files[r->n_files++];
    f->path = path;
    f->records = records;
    f->bad = bad;
    f->tail = tail_bytes;
    f->err = err;
}

/* soak_report_input_failed: see report.h. */
int soak_report_input_failed(const soak_report *r)
{
    size_t i;

    for (i = 0; i < SOAK_INPUT_COUNT; i++) {
        if (r->in[i].given && r->in[i].err != 0) {
            return 1;
        }
    }
    for (i = 0; i < r->n_files; i++) {
        if (r->files[i].err != 0) {
            return 1;
        }
    }
    return r->store_unlisted_err;
}

/* ---- analysis ---- */

/* Whether a log's times can be compared with the recorder's. */
typedef enum boot_state { BOOT_UNKNOWN = 0, BOOT_MATCH, BOOT_DIFFERS } boot_state;

/* What the readings analysis found for one sensor. */
typedef struct sensor_result {
    uint64_t matched;
    uint64_t mismatched;
    uint64_t not_stored;
    uint64_t lost;
    uint64_t unknown;
    uint64_t without_sample;
    uint64_t sample_no_time;     /* sample lines without a time */
    uint64_t stored_no_time;     /* records without a time */
    int attempts_known;
    int join_known;              /* both storage and the capture log read */
    uint64_t capture_restarts;
    uint64_t time_gaps_count;
    uint64_t time_missing;
    const char *latency_unknown; /* why latency is unknown, or NULL */
} sensor_result;

typedef struct report_ctx {
    soak_report *r;
    FILE *out;
    const char *label;
    int rebooted;                /* a boot ID changed or differs */
    boot_state cap_boot;         /* over the captures that have data */
    boot_state time[SENSOR_COUNT]; /* can this sensor's times be used */
    int store_known;             /* storage was given and read whole */
    int hub_final;               /* every hub run logged its exit */
    uint64_t findings;
    sensor_result res[SENSOR_COUNT];
} report_ctx;

/* line_start: "<DATA> report=<section>". */
static void line_start(report_ctx *c, const char *section)
{
    fprintf(c->out, "%s report=%s", c->label, section);
}

/* put_opt: " key=v", or " key=none" when the value was not given. */
static void put_opt(report_ctx *c, const char *key, int have, uint64_t v)
{
    if (have) {
        fprintf(c->out, " %s=%" PRIu64, key, v);
    } else {
        fprintf(c->out, " %s=none", key);
    }
}

/* cmp_u64: qsort order of plain numbers. */
static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;

    return x < y ? -1 : x > y;
}

/* cmp_sample_mono: qsort order of sample lines by time. */
static int cmp_sample_mono(const void *a, const void *b)
{
    const sample *x = a;
    const sample *y = b;

    return x->mono < y->mono ? -1 : x->mono > y->mono;
}

/* cmp_rec_mono: qsort order of stored records by time. */
static int cmp_rec_mono(const void *a, const void *b)
{
    const rec_ent *x = a;
    const rec_ent *y = b;

    return x->mono < y->mono ? -1 : x->mono > y->mono;
}

/* data_label: SIMULATED, MIXED, LIVE or UNKNOWN over every input. */
static const char *data_label(const soak_report *r, uint64_t *live,
                              uint64_t *sim)
{
    size_t i;

    *live = r->live_records;
    *sim = r->simulated_records;
    for (i = 0; i < SOAK_INPUT_COUNT; i++) {
        *live += r->in[i].live;
        *sim += r->in[i].simulated;
    }
    if (*sim > 0 && *live > 0) {
        return "MIXED";
    }
    return *sim > 0 ? "SIMULATED" : *live > 0 ? "LIVE" : "UNKNOWN";
}

static const char *const boot_words[] = { "unknown", "match", "differs" };

/*
 * boot_state_of: a log's boot IDs against the recorder's. It differs if
 * any ID differs; it matches only if every run logged the recorder's ID
 * (runs: the number of starts that should each have logged one).
 */
static boot_state boot_state_of(const soak_report *r, const char *seen,
                                uint64_t lines, uint64_t differs,
                                uint64_t missing, uint64_t runs)
{
    if (differs > 0 ||
        (lines > 0 && r->have_boot && strcmp(seen, r->boot) != 0)) {
        return BOOT_DIFFERS;
    }
    if (r->have_boot && lines > 0 && missing == 0 && lines >= runs) {
        return BOOT_MATCH;
    }
    return BOOT_UNKNOWN;
}

/* hub_boot: the boot state of the hub's log. */
static boot_state hub_boot(const soak_report *r)
{
    /* A hub refused before it logs its boot ID (a held lock, say) never
     * stores anything, so only the runs that opened storage must have
     * logged one. */
    return boot_state_of(r, r->hub_boot_seen, r->hub_boot_lines,
                         r->hub_boot_differs, r->hub_boot_missing,
                         r->hub_store_opens);
}

/* capture_boot: the boot state of one capture log. */
static boot_state capture_boot(const soak_report *r, int sensor)
{
    const sensor_state *s = &r->sensor[sensor];

    return boot_state_of(r, s->boot_seen, s->boot_lines, s->boot_differs,
                         s->boot_missing, s->runs.starts);
}

/* window: the recorder's monotonic span, if a sensor's times can be
 * compared with it. */
static int window(const report_ctx *c, int sensor, uint64_t *from,
                  uint64_t *to)
{
    const soak_report *r = c->r;

    if (c->time[sensor] != BOOT_MATCH || !r->have_start || !r->have_stop_mono ||
        r->stop_mono < r->start_mono) {
        return 0;
    }
    *from = r->start_mono;
    *to = r->stop_mono;
    return 1;
}

/* write_inputs: one line per input. */
static void write_inputs(report_ctx *c)
{
    soak_report *r = c->r;
    size_t i;

    for (i = 0; i < SOAK_INPUT_COUNT; i++) {
        const input_state *is = &r->in[i];

        line_start(c, "inputs");
        fprintf(c->out, " input=%s file=%s", input_names[i],
                is->path != NULL ? is->path : "none");
        if (!is->given) {
            fputs(" status=not_given", c->out);
        } else if (is->err != 0) {
            fprintf(c->out, " status=error errno=%d", is->err);
        } else {
            fputs(" status=ok", c->out);
        }
        fprintf(c->out, " lines=%" PRIu64 " live=%" PRIu64 " simulated=%"
                PRIu64 " unknown_label=%" PRIu64 " unlabeled=%" PRIu64 "\n",
                is->lines, is->live, is->simulated, is->unknown_label,
                is->unlabeled);
    }
    for (i = 0; i < r->n_files; i++) {
        const store_file *f = &r->files[i];

        line_start(c, "inputs");
        fprintf(c->out, " input=store file=%s", f->path);
        if (f->err != 0) {
            fprintf(c->out, " status=error errno=%d", f->err);
        } else {
            fputs(" status=ok", c->out);
        }
        fprintf(c->out, " records=%" PRIu64 " bad=%" PRIu64 " tail_bytes=%"
                PRIu64 "\n", f->records, f->bad, f->tail);
    }
}

/* write_run: boot IDs, clocks, and whether the run was uninterrupted. */
static void write_run(report_ctx *c)
{
    soak_report *r = c->r;
    boot_state hub = hub_boot(r);
    const char *uninterrupted;

    if (c->rebooted) {
        uninterrupted = "no";
    } else if (r->have_stop && r->boot_changed == 0 && hub == BOOT_MATCH &&
               c->cap_boot == BOOT_MATCH) {
        uninterrupted = "yes";
    } else {
        uninterrupted = "unknown";
    }
    line_start(c, "run");
    fprintf(c->out, " boot_id=%s", r->have_boot ? r->boot : "none");
    put_opt(c, "start_mono_ns", r->have_start, r->start_mono);
    fprintf(c->out, " start_realtime_ns=%s", r->have_start ? r->start_real
                                                           : "none");
    fprintf(c->out, " stop=%s", r->have_stop ? "yes" : "no");
    put_opt(c, "stop_mono_ns", r->have_stop_mono, r->stop_mono);
    fprintf(c->out, " stop_realtime_ns=%s stop_reason=%s",
            r->have_stop ? r->stop_real : "none",
            r->have_stop ? r->stop_reason : "none");
    if (r->have_start && r->have_stop_mono && r->stop_mono >= r->start_mono) {
        fprintf(c->out, " duration_ns=%" PRIu64, r->stop_mono - r->start_mono);
    } else {
        fputs(" duration_ns=unknown", c->out);
    }
    if (r->boot_changed < 0) {
        fputs(" boot_changed=unknown", c->out);
    } else {
        fprintf(c->out, " boot_changed=%d", r->boot_changed);
    }
    fprintf(c->out, " hub_boot=%s capture_boot=%s uninterrupted=%s\n",
            boot_words[hub], boot_words[c->cap_boot], uninterrupted);
}

/* write_recorder: the recorder's own coverage. */
static void write_recorder(report_ctx *c)
{
    soak_report *r = c->r;
    size_t i;

    line_start(c, "recorder");
    fprintf(c->out, " samples=%" PRIu64, r->samples);
    if (r->boot_changed != 1 && r->have_start && r->have_stop_mono &&
        r->have_rec_interval && r->stop_mono >= r->start_mono) {
        fprintf(c->out, " expected_samples=%" PRIu64,
                (r->stop_mono - r->start_mono) / r->rec_interval + 1 +
                    (uint64_t)r->final_seen);
    } else {
        fputs(" expected_samples=unknown", c->out);
    }
    put_opt(c, "interval_ns", r->have_rec_interval, r->rec_interval);
    put_opt(c, "max_spacing_ns", r->have_spacing, r->max_spacing);
    fprintf(c->out, " spacing_gaps=%" PRIu64 " late_lines=%" PRIu64
            " missed_samples=%" PRIu64 " scan_error_samples=%" PRIu64
            " log_errors=%" PRIu64 " log_truncations=%" PRIu64
            " recorder_errors=%" PRIu64 " final_sample=%s\n",
            r->spacing_gaps, r->late_lines, r->missed_samples,
            r->scan_error_samples, r->log_errors, r->log_truncations,
            r->recorder_errors, r->final_seen ? "yes" : "no");
    for (i = 0; i < r->n_gaps; i++) {
        line_start(c, "recorder_gap");
        fprintf(c->out, " from_mono_ns=%" PRIu64 " to_mono_ns=%" PRIu64
                " spacing_ns=%" PRIu64 "\n", r->gaps[i].from, r->gaps[i].to,
                r->gaps[i].to - r->gaps[i].from);
    }
}

/* put_series: <name>_first, _min, _max, _last (or a subset). */
static void put_series(report_ctx *c, const char *name, const series *s,
                       int first, int min, int max, int last)
{
    char key[48];

    if (first) {
        (void)snprintf(key, sizeof key, "%s_first", name);
        put_opt(c, key, s->n > 0, s->first);
    }
    if (min) {
        (void)snprintf(key, sizeof key, "%s_min", name);
        put_opt(c, key, s->n > 0, s->min);
    }
    if (max) {
        (void)snprintf(key, sizeof key, "%s_max", name);
        put_opt(c, key, s->n > 0, s->max);
    }
    if (last) {
        (void)snprintf(key, sizeof key, "%s_last", name);
        put_opt(c, key, s->n > 0, s->last);
    }
}

/* write_processes: per role, its instances and missing periods. */
static void write_processes(report_ctx *c)
{
    soak_report *r = c->r;
    int role;
    size_t i;

    for (role = 0; role < ROLE_COUNT; role++) {
        const role_state *rs = &r->role[role];
        int st;

        line_start(c, "process");
        fprintf(c->out, " role=%s", role_names[role]);
        for (st = 0; st < ST_NOT_EXPECTED; st++) {
            fprintf(c->out, " %s=%" PRIu64, status_names[st], rs->status[st]);
        }
        fprintf(c->out, " restarts=%" PRIu64 " instances=%zu "
                "instances_not_listed=%" PRIu64 " missing_periods=%" PRIu64
                " unreadable_proc_lines=%" PRIu64 "\n", rs->restarts,
                rs->n_inst, rs->inst_not_listed, rs->missing_periods,
                rs->unreadable_lines);
        for (i = 0; i < rs->n_inst; i++) {
            const instance *in = &rs->inst[i];

            line_start(c, "instance");
            fprintf(c->out, " role=%s pid=%" PRIu64 " start_ticks=%" PRIu64,
                    role_names[role], in->pid, in->start_ticks);
            put_opt(c, "first_mono_ns", in->have_mono, in->first_mono);
            put_opt(c, "last_mono_ns", in->have_mono, in->last_mono);
            fprintf(c->out, " samples=%" PRIu64, in->samples);
            put_series(c, "cpu_ms", &in->cpu_ms, 1, 0, 0, 1);
            put_opt(c, "cpu_pct_x100_min", in->cpu_pct.n > 0,
                    in->cpu_pct.min);
            put_opt(c, "cpu_pct_x100_mean", in->cpu_pct.n > 0,
                    in->cpu_pct.n > 0 ? in->cpu_pct.sum / in->cpu_pct.n : 0);
            put_opt(c, "cpu_pct_x100_max", in->cpu_pct.n > 0,
                    in->cpu_pct.max);
            fprintf(c->out, " cpu_pct_samples=%" PRIu64, in->cpu_pct.n);
            put_series(c, "rss_kb", &in->rss, 1, 1, 1, 1);
            put_series(c, "hwm_kb", &in->hwm, 0, 0, 1, 0);
            put_series(c, "fds", &in->fds, 1, 0, 1, 1);
            fprintf(c->out, " unreadable_values=%" PRIu64 "\n",
                    in->unreadable);
        }
        for (i = 0; i < rs->n_periods; i++) {
            const period *p = &rs->periods[i];

            line_start(c, "missing_period");
            fprintf(c->out, " role=%s", role_names[role]);
            put_opt(c, "from_mono_ns", p->have_from, p->from);
            if (p->open) {
                fputs(" to_mono_ns=open", c->out);
            } else {
                put_opt(c, "to_mono_ns", p->have_to, p->to);
            }
            fprintf(c->out, " samples=%" PRIu64 "\n", p->samples);
        }
    }
}

/* write_program_runs: starts, exits and the exit lines of one program. */
static void write_program_runs(report_ctx *c, const char *name,
                               const program_runs *p, int is_hub)
{
    size_t i;

    line_start(c, "runs");
    fprintf(c->out, " program=%s starts=%" PRIu64 " exits=%" PRIu64
            " %s=%" PRIu64 " no_exit=%" PRIu64 "\n", name, p->starts,
            p->exits, is_hub ? "exit_nonzero" : "exit_not_stopped",
            p->bad_exits, p->starts > p->exits ? p->starts - p->exits : 0);
    for (i = 0; i < p->n_list; i++) {
        line_start(c, "exit");
        fprintf(c->out, " program=%s", name);
        put_opt(c, "mono_ns", p->list[i].have_mono, p->list[i].mono);
        fprintf(c->out, " %s=%s\n", is_hub ? "status" : "result",
                p->list[i].what);
    }
}

/* write_storage_and_recovery: the storage files and every recovery. */
static void write_storage_and_recovery(report_ctx *c)
{
    soak_report *r = c->r;
    const char *match;
    size_t i;

    line_start(c, "storage");
    fprintf(c->out, " files=%zu records=%" PRIu64 " bad=%" PRIu64
            " tail_bytes=%" PRIu64 " sequence_breaks=%" PRIu64
            " start_records=%" PRIu64 " light_records=%zu soil_records=%zu"
            " simulated_records=%" PRIu64 "\n", r->n_files, r->records,
            r->bad, r->tail, r->seq_breaks, r->start_records,
            r->sensor[0].n_recs, r->sensor[1].n_recs, r->simulated_records);
    /* A skipped middle record stays in the file, so the last recovery's
     * skipped count should equal the bad records storage reads now. */
    match = !r->have_last_skipped ? "unknown"
            : r->last_skipped == r->bad ? "yes" : "no";
    line_start(c, "recovery");
    fprintf(c->out, " events=%" PRIu64 " not_ok=%" PRIu64, r->recov_events,
            r->recov_not_ok);
    put_opt(c, "last_skipped_records", r->have_last_skipped,
            r->last_skipped);
    fprintf(c->out, " store_bad_records=%" PRIu64 " skipped_match=%s "
            "removed_bytes_total=%" PRIu64 "\n", r->bad, match,
            r->removed_total);
    for (i = 0; i < r->n_recov; i++) {
        const recovery_event *e = &r->recov[i];

        line_start(c, "recovery_event");
        put_opt(c, "mono_ns", e->have_mono, e->mono);
        fprintf(c->out, " result=%s valid_records=%s skipped_records=%s "
                "removed_bytes=%s next_sequence=%s\n", e->result, e->valid,
                e->skipped, e->removed, e->next);
    }
}

/* cmp_sync_mono: qsort order of the store_sync lines. */
static int cmp_sync_mono(const void *a, const void *b)
{
    const sync_ent *x = a;
    const sync_ent *y = b;

    return x->mono < y->mono ? -1 : x->mono > y->mono;
}

/*
 * find_sync: the earliest store_sync at or after mono whose range holds
 * seq (r->syncs sorted by mono). Returns 1 with *sync_mono set.
 */
static int find_sync(const soak_report *r, uint64_t seq, uint64_t mono,
                     uint64_t *sync_mono)
{
    size_t lo = 0;
    size_t hi = r->n_syncs;
    size_t k;

    while (lo < hi) {                    /* the first sync with mono >= */
        size_t mid = lo + (hi - lo) / 2;

        if (r->syncs[mid].mono < mono) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    for (k = lo; k < r->n_syncs; k++) {
        if (r->syncs[k].first <= seq && seq <= r->syncs[k].last) {
            *sync_mono = r->syncs[k].mono;
            return 1;
        }
    }
    return 0;
}

/* write_latency: sample-to-storage latency of one sensor (design.md). */
static int write_latency(report_ctx *c, int sensor)
{
    soak_report *r = c->r;
    sensor_state *s = &r->sensor[sensor];
    sensor_result *res = &c->res[sensor];
    uint64_t *lat = NULL;
    uint64_t no_time = 0;
    uint64_t no_sync = 0;
    uint64_t sum = 0;
    size_t n = 0;
    size_t i;

    line_start(c, "latency");
    fprintf(c->out, " sensor=%s", sensor_names[sensor]);
    if (!c->store_known) {
        res->latency_unknown = "no_store";
    } else if (c->time[sensor] != BOOT_MATCH) {
        res->latency_unknown = c->time[sensor] == BOOT_DIFFERS
                                   ? "boot" : "boot_id_missing";
    }
    if (res->latency_unknown != NULL) {
        fprintf(c->out, " status=unknown reason=%s\n", res->latency_unknown);
        return 0;
    }
    if (s->n_recs > 0) {
        lat = malloc(s->n_recs * sizeof *lat);
        if (lat == NULL) {
            fputc('\n', c->out);
            return ENOMEM;
        }
    }
    for (i = 0; i < s->n_recs; i++) {
        uint64_t sync_mono;

        if (s->recs[i].mono == 0) {
            no_time++;
        } else if (!find_sync(r, s->recs[i].sequence, s->recs[i].mono,
                              &sync_mono)) {
            no_sync++;
        } else {
            lat[n] = sync_mono - s->recs[i].mono;
            sum += lat[n];
            n++;
        }
    }
    fprintf(c->out, " status=ok measured=%zu no_time=%" PRIu64 " no_sync=%"
            PRIu64, n, no_time, no_sync);
    if (n == 0) {
        fputs(" min_ns=none p50_ns=none p95_ns=none max_ns=none "
              "mean_ns=none\n", c->out);
    } else {
        /* nearest rank: the smallest value with p% at or below it */
        size_t r50 = (50 * n + 99) / 100;
        size_t r95 = (95 * n + 99) / 100;

        qsort(lat, n, sizeof *lat, cmp_u64);
        fprintf(c->out, " min_ns=%" PRIu64 " p50_ns=%" PRIu64 " p95_ns=%"
                PRIu64 " max_ns=%" PRIu64 " mean_ns=%" PRIu64 "\n", lat[0],
                lat[r50 - 1], lat[r95 - 1], lat[n - 1], sum / n);
    }
    free(lat);
    return 0;
}

/* lost_before_sync: a reading never stored is lost if it was sampled
 * before the hub's last sync (same boot) and the hub has finished (every
 * run logged its exit); else unknown: it may still have been in flight. */
static int lost_before_sync(const report_ctx *c, int sensor, uint64_t mono)
{
    const soak_report *r = c->r;

    return c->time[sensor] == BOOT_MATCH && c->hub_final &&
           r->have_last_sync && mono <= r->last_sync_mono;
}

/* put_known: " key=v", or " key=unknown". */
static void put_known(report_ctx *c, const char *key, int known, uint64_t v)
{
    if (known) {
        fprintf(c->out, " %s=%" PRIu64, key, v);
    } else {
        fprintf(c->out, " %s=unknown", key);
    }
}

/* run_starts_between: a capture run started in (a_ns, b_ns]. */
static int run_starts_between(const sensor_state *s, uint64_t a_ns,
                              uint64_t b_ns)
{
    size_t k;

    for (k = 0; k < s->n_run_mono; k++) {
        if (s->run_mono[k] > a_ns && s->run_mono[k] <= b_ns) {
            return 1;
        }
    }
    return 0;
}

/*
 * find_gaps: detected gaps and capture restarts from the source numbers of
 * the stored records, in storage order (call before they are sorted). A
 * new capture run is seen from its numbers (they repeat or go down) or,
 * when the times can be used, from a hub_sink_open between two records. A
 * new run whose first saved number is above 1 is missing its earlier
 * readings. The first record after a later START only sets a baseline.
 */
static void find_gaps(report_ctx *c, int sensor)
{
    sensor_state *s = &c->r->sensor[sensor];
    sensor_result *res = &c->res[sensor];
    int use_runs = c->time[sensor] != BOOT_DIFFERS;
    size_t k;

    for (k = 1; k < s->n_recs; k++) {
        const rec_ent *a = &s->recs[k - 1];
        const rec_ent *b = &s->recs[k];
        uint64_t p = a->src;
        uint64_t n = b->src;
        uint64_t miss = 0;
        uint64_t after = p;

        if (b->after_start) {
            continue;
        }
        if (n <= p || (use_runs && a->mono != 0 && b->mono != 0 &&
                       run_starts_between(s, a->mono, b->mono))) {
            res->capture_restarts++;
            miss = n > 1 ? n - 1 : 0;
            after = 0;
        } else if (n > p + 1) {
            miss = n - p - 1;
        }
        if (miss > 0) {
            s->detected_gaps++;
            s->detected_missing += miss;
            if (s->n_det < SOAK_REPORT_LIST_MAX) {
                s->det[s->n_det].after = after;
                s->det[s->n_det].missing = miss;
                s->n_det++;
            }
        }
    }
    /* a restart with nothing stored between still shows in the log */
    if (s->runs.starts > 1 && s->runs.starts - 1 > res->capture_restarts) {
        res->capture_restarts = s->runs.starts - 1;
    }
}

/* join_readings: match each sample line to its stored record by time
 * (both from capture's clock) and check the source number. */
static void join_readings(report_ctx *c, int sensor)
{
    sensor_state *s = &c->r->sensor[sensor];
    sensor_result *res = &c->res[sensor];
    size_t i = 0;
    size_t j = 0;

    while (i < s->n_samples && !s->samples[i].have_mono) {
        res->sample_no_time++;
        i++;
    }
    while (j < s->n_recs && s->recs[j].mono == 0) {
        res->stored_no_time++;
        j++;
    }
    if (!res->join_known) {
        return;
    }
    while (i < s->n_samples || j < s->n_recs) {
        if (j == s->n_recs ||
            (i < s->n_samples && s->samples[i].mono < s->recs[j].mono)) {
            res->not_stored++;
            if (lost_before_sync(c, sensor, s->samples[i].mono)) {
                res->lost++;
            } else {
                res->unknown++;
            }
            i++;
        } else if (i == s->n_samples || s->recs[j].mono < s->samples[i].mono) {
            res->without_sample++;
            j++;
        } else {
            if (s->recs[j].src == s->samples[i].seq) {
                res->matched++;
            } else {
                res->mismatched++;
            }
            i++;
            j++;
        }
    }
}

/* write_not_stored: the samples with no record, in time order. */
static void write_not_stored(report_ctx *c, int sensor)
{
    const sensor_state *s = &c->r->sensor[sensor];
    size_t listed = 0;
    size_t i;
    size_t j = 0;

    if (!c->res[sensor].join_known) {
        return;
    }
    for (i = 0; i < s->n_samples && listed < SOAK_REPORT_LIST_MAX; i++) {
        if (!s->samples[i].have_mono) {
            continue;
        }
        while (j < s->n_recs && s->recs[j].mono < s->samples[i].mono) {
            j++;
        }
        if (j < s->n_recs && s->recs[j].mono == s->samples[i].mono) {
            continue;
        }
        line_start(c, "not_stored");
        fprintf(c->out, " sensor=%s source_sequence=%" PRIu64 " mono_ns=%"
                PRIu64 " class=%s\n", sensor_names[sensor],
                s->samples[i].seq, s->samples[i].mono,
                lost_before_sync(c, sensor, s->samples[i].mono) ? "lost"
                                                                : "unknown");
        listed++;
    }
}

/* time_gap_of: whether two stored times are a time gap, and its size. */
static int time_gap_of(uint64_t a_ns, uint64_t b_ns, uint64_t interval_ns,
                       uint64_t *missing)
{
    if (a_ns == 0 || b_ns - a_ns <= interval_ns + interval_ns / 2) {
        return 0;
    }
    *missing = (b_ns - a_ns + interval_ns / 2) / interval_ns - 1;
    return 1;
}

/* write_losses: the three loss classes of one sensor (design.md). */
static void write_losses(report_ctx *c, int sensor)
{
    soak_report *r = c->r;
    const sensor_state *s = &r->sensor[sensor];
    sensor_result *res = &c->res[sensor];
    uint64_t interval_ns = r->interval_ns[sensor];
    int times_ok = c->time[sensor] == BOOT_MATCH && c->store_known;
    uint64_t from_ns = 0;
    uint64_t to_ns = 0;
    int have_window = window(c, sensor, &from_ns, &to_ns);
    uint64_t missing;
    size_t first = 0;
    size_t listed = 0;
    size_t k;

    if (times_ok) {
        for (k = 1; k < s->n_recs; k++) {
            if (time_gap_of(s->recs[k - 1].mono, s->recs[k].mono,
                            interval_ns, &missing)) {
                res->time_gaps_count++;
                res->time_missing += missing;
            }
        }
    }
    line_start(c, "losses");
    fprintf(c->out, " sensor=%s", sensor_names[sensor]);
    put_known(c, "detected_gaps", c->store_known, s->detected_gaps);
    put_known(c, "detected_missing", c->store_known, s->detected_missing);
    put_known(c, "possible_capture_restarts", c->store_known,
              res->capture_restarts);
    put_known(c, "possible_hub_restarts", c->store_known,
              r->start_records > 0 ? r->start_records - 1 : 0);
    fprintf(c->out, " possible_gap_lines=%" PRIu64, s->possible_gap_lines);
    put_known(c, "time_gaps", times_ok, res->time_gaps_count);
    put_known(c, "time_gap_missing_estimate", times_ok, res->time_missing);
    while (first < s->n_recs && s->recs[first].mono == 0) {
        first++;
    }
    if (have_window && c->store_known && first < s->n_recs) {
        uint64_t a = s->recs[first].mono;
        uint64_t b = s->recs[s->n_recs - 1].mono;

        fprintf(c->out, " unknown_start_ns=%" PRIu64 " unknown_end_ns=%"
                PRIu64 "\n", a > from_ns ? a - from_ns : 0,
                to_ns > b ? to_ns - b : 0);
    } else {
        fputs(" unknown_start_ns=unknown unknown_end_ns=unknown\n", c->out);
    }
    for (k = 0; c->store_known && k < s->n_det; k++) {
        line_start(c, "detected_gap");
        fprintf(c->out, " sensor=%s after_source_sequence=%" PRIu64
                " missing=%" PRIu64 "\n", sensor_names[sensor],
                s->det[k].after, s->det[k].missing);
    }
    for (k = 1; times_ok && k < s->n_recs && listed < SOAK_REPORT_LIST_MAX;
         k++) {
        uint64_t a = s->recs[k - 1].mono;
        uint64_t b = s->recs[k].mono;

        if (time_gap_of(a, b, interval_ns, &missing)) {
            line_start(c, "time_gap");
            fprintf(c->out, " sensor=%s from_mono_ns=%" PRIu64 " to_mono_ns=%"
                    PRIu64 " gap_ns=%" PRIu64 " missing_estimate=%" PRIu64
                    "\n", sensor_names[sensor], a, b, b - a, missing);
            listed++;
        }
    }
}

/* write_readings: attempts, storage, the sample-to-record join, and the
 * losses of one sensor. Sorts the sensor's lists by time. */
static void write_readings(report_ctx *c, int sensor)
{
    soak_report *r = c->r;
    sensor_state *s = &r->sensor[sensor];
    sensor_result *res = &c->res[sensor];
    const input_state *is = &r->in[SOAK_INPUT_LIGHT + sensor];
    uint64_t interval_ns = r->interval_ns[sensor];
    uint64_t from_ns = 0;
    uint64_t to_ns = 0;
    int have_window = window(c, sensor, &from_ns, &to_ns);
    int log_read = is->lines > 0 && !(is->given && is->err != 0);
    int sk = c->store_known;
    int jk;

    res->attempts_known = log_read && s->sample_lines > 0 &&
                          s->seq_gaps == 0;
    res->join_known = log_read && c->store_known;
    jk = res->join_known;
    find_gaps(c, sensor);               /* needs storage order */
    /* qsort needs a non-NULL array even for 0 elements */
    if (s->n_samples > 0) {
        qsort(s->samples, s->n_samples, sizeof *s->samples, cmp_sample_mono);
    }
    if (s->n_recs > 0) {
        qsort(s->recs, s->n_recs, sizeof *s->recs, cmp_rec_mono);
    }
    join_readings(c, sensor);

    line_start(c, "readings");
    fprintf(c->out, " sensor=%s interval_ns=%" PRIu64, sensor_names[sensor],
            interval_ns);
    /* the interval slots that start in [from, to): a sample is due at the
     * start of each, so a partial last slot counts (48 h at 10 s: 17,280) */
    put_known(c, "planned", have_window,
              (to_ns - from_ns) / interval_ns +
                  ((to_ns - from_ns) % interval_ns != 0));
    put_known(c, "attempts", res->attempts_known, s->sample_lines);
    fprintf(c->out, " sample_lines=%" PRIu64 " sample_seq_gaps=%" PRIu64
            " capture_runs=%" PRIu64, s->sample_lines, s->seq_gaps,
            s->runs.starts);
    put_known(c, "stored", sk, s->n_recs);
    put_known(c, "stored_valid", sk, s->valid);
    put_known(c, "stored_invalid", sk, s->invalid);
    put_known(c, "matched", jk, res->matched);
    put_known(c, "mismatched", jk, res->mismatched);
    put_known(c, "sampled_not_stored", jk, res->not_stored);
    put_known(c, "lost", jk, res->lost);
    put_known(c, "unknown", jk, res->unknown);
    put_known(c, "stored_without_sample", jk, res->without_sample);
    fprintf(c->out, " sample_no_time=%" PRIu64, res->sample_no_time);
    put_known(c, "stored_no_time", sk, res->stored_no_time);
    fprintf(c->out, " hub_drops=%" PRIu64 " hub_accepted_lines=%" PRIu64
            " hub_rejected_lines=%" PRIu64 "\n", s->drops, s->accepted,
            s->rejected);
    write_not_stored(c, sensor);
    write_losses(c, sensor);
}

/* hub_log_read: the hub's log gave lines and no read error. */
static int hub_log_read(const soak_report *r)
{
    const input_state *is = &r->in[SOAK_INPUT_HUB];

    return is->lines > 0 && !(is->given && is->err != 0);
}

/* write_counts: the recorder's last view of each log's counters. */
static void write_counts(report_ctx *c)
{
    soak_report *r = c->r;
    int src;
    int sensor;

    for (src = SOAK_INPUT_HUB; src < SOAK_INPUT_COUNT; src++) {
        const counts_line *cl = &r->counts[src];

        line_start(c, "counts");
        fprintf(c->out, " source=%s", input_names[src]);
        if (!cl->have || cl->valid < 0) {
            fputs(" counters_valid=unknown", c->out);
        } else {
            fprintf(c->out, " counters_valid=%d", cl->valid);
        }
        put_opt(c, "unexpected_resets", cl->have && cl->have_resets,
                cl->resets);
        put_opt(c, "duplicate_samples", cl->have && cl->have_dups, cl->dups);
        put_opt(c, "unlabeled_lines", cl->have_unlabeled, cl->unlabeled);
        fputc('\n', c->out);
    }
    for (sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        const sensor_state *s = &r->sensor[sensor];

        line_start(c, "cross_check");
        fprintf(c->out, " sensor=%s hub_accepted_lines=%" PRIu64
                " stored=%zu match=%s\n", sensor_names[sensor], s->accepted,
                s->n_recs, !hub_log_read(r) ? "unknown"
                           : s->accepted == s->n_recs ? "yes" : "no");
    }
}

/* finding: one finding line; the fields are preformatted. */
static void finding(report_ctx *c, const char *code, const char *fmt, ...)
{
    va_list ap;

    line_start(c, "finding");
    fprintf(c->out, " code=%s", code);
    va_start(ap, fmt);
    (void)vfprintf(c->out, fmt, ap);
    va_end(ap);
    fputc('\n', c->out);
    c->findings++;
}

/* write_findings: one line per notable fact, then the summary. */
static void write_findings(report_ctx *c, uint64_t live, uint64_t sim)
{
    soak_report *r = c->r;
    size_t i;
    int k;

    for (i = 0; i < SOAK_INPUT_COUNT; i++) {
        if (r->in[i].given && r->in[i].err != 0) {
            finding(c, "input_error", " input=%s file=%s errno=%d",
                    input_names[i], r->in[i].path != NULL ? r->in[i].path
                                                          : "none",
                    r->in[i].err);
        }
    }
    for (i = 0; i < r->n_files; i++) {
        if (r->files[i].err != 0) {
            finding(c, "input_error", " input=store file=%s errno=%d",
                    r->files[i].path, r->files[i].err);
        }
    }
    if (live > 0 && sim > 0) {
        finding(c, "mixed_labels", " live_lines=%" PRIu64
                " simulated_lines=%" PRIu64, live, sim);
    } else if (sim > 0) {
        finding(c, "simulated_data", " simulated_lines=%" PRIu64, sim);
    }
    if (!r->have_stop) {
        finding(c, "no_stop", "%s", "");
    }
    if (c->rebooted) {
        finding(c, "reboot", " boot_changed=%d hub_boot_differs=%" PRIu64
                " capture_boot_differs=%" PRIu64, r->boot_changed,
                r->hub_boot_differs,
                r->sensor[0].boot_differs + r->sensor[1].boot_differs);
    }
    if (r->spacing_gaps > 0) {
        finding(c, "recorder_gap", " count=%" PRIu64, r->spacing_gaps);
    }
    if (r->recorder_errors > 0) {
        finding(c, "recorder_errors", " count=%" PRIu64, r->recorder_errors);
    }
    if (r->log_errors + r->log_truncations > 0) {
        finding(c, "recorder_log_errors", " errors=%" PRIu64
                " truncations=%" PRIu64, r->log_errors, r->log_truncations);
    }
    if (r->unknown_samples > 0) {
        finding(c, "unknown_samples", " count=%" PRIu64, r->unknown_samples);
    }
    for (k = 0; k < ROLE_COUNT; k++) {
        const role_state *rs = &r->role[k];

        if (rs->status[ST_MISSING] > 0) {
            finding(c, "process_missing", " role=%s samples=%" PRIu64,
                    role_names[k], rs->status[ST_MISSING]);
        }
        if (rs->restarts > 0) {
            finding(c, "process_restart", " role=%s count=%" PRIu64,
                    role_names[k], rs->restarts);
        }
        if (rs->status[ST_DUPLICATE] + rs->status[ST_ZOMBIE] +
                rs->status[ST_STOPPED] > 0) {
            finding(c, "process_state", " role=%s duplicate=%" PRIu64
                    " zombie=%" PRIu64 " stopped=%" PRIu64, role_names[k],
                    rs->status[ST_DUPLICATE], rs->status[ST_ZOMBIE],
                    rs->status[ST_STOPPED]);
        }
    }
    if (r->hub_runs.starts > r->hub_runs.exits) {
        finding(c, "run_without_exit", " program=hub count=%" PRIu64,
                r->hub_runs.starts - r->hub_runs.exits);
    }
    if (r->hub_runs.starts > r->hub_boot_lines + r->hub_boot_missing) {
        /* refused before its boot ID, e.g. by a held lock */
        finding(c, "hub_start_without_boot_id", " count=%" PRIu64,
                r->hub_runs.starts - r->hub_boot_lines - r->hub_boot_missing);
    }
    if (r->hub_runs.bad_exits > 0) {
        finding(c, "hub_exit_nonzero", " count=%" PRIu64,
                r->hub_runs.bad_exits);
    }
    for (k = 0; k < SENSOR_COUNT; k++) {
        const program_runs *p = &r->sensor[k].runs;

        if (p->starts > p->exits) {
            finding(c, "run_without_exit", " program=%s count=%" PRIu64,
                    sensor_names[k], p->starts - p->exits);
        }
        if (p->bad_exits > 0) {
            finding(c, "capture_exit_not_stopped", " sensor=%s count=%"
                    PRIu64, sensor_names[k], p->bad_exits);
        }
    }
    if (r->n_files == 0 && r->records + r->bad == 0 && !r->store_unlisted) {
        finding(c, "no_store", "%s", "");
    }
    if (r->store_unlisted) {
        finding(c, "store_files_not_listed", "%s", "");
    }
    if (r->bad > 0) {
        finding(c, "store_bad_records", " count=%" PRIu64, r->bad);
    }
    if (r->seq_breaks > 0) {
        finding(c, "store_sequence_breaks", " count=%" PRIu64, r->seq_breaks);
    }
    if (r->tail > 0) {
        finding(c, "store_tail_bytes", " count=%" PRIu64, r->tail);
    }
    if (r->recov_not_ok > 0) {
        finding(c, "recovery_refused", " count=%" PRIu64, r->recov_not_ok);
    }
    if (r->have_last_skipped && r->last_skipped > 0) {
        finding(c, "recovery_skipped", " skipped_records=%" PRIu64,
                r->last_skipped);
    }
    if (r->have_last_skipped && r->last_skipped != r->bad) {
        finding(c, "recovery_mismatch", " last_skipped_records=%" PRIu64
                " store_bad_records=%" PRIu64, r->last_skipped, r->bad);
    }
    for (k = 0; k < SENSOR_COUNT; k++) {
        const sensor_state *s = &r->sensor[k];
        const sensor_result *res = &c->res[k];
        const char *n = sensor_names[k];

        if (!res->attempts_known) {
            finding(c, "attempts_unknown", " sensor=%s", n);
        }
        if (res->lost > 0) {
            finding(c, "readings_lost", " sensor=%s count=%" PRIu64, n,
                    res->lost);
        }
        if (res->unknown > 0) {
            finding(c, "readings_unknown", " sensor=%s count=%" PRIu64, n,
                    res->unknown);
        }
        if (s->drops > 0) {
            finding(c, "readings_dropped", " sensor=%s count=%" PRIu64, n,
                    s->drops);
        }
        if (res->mismatched > 0) {
            finding(c, "readings_mismatched", " sensor=%s count=%" PRIu64, n,
                    res->mismatched);
        }
        if (res->without_sample > 0) {
            finding(c, "stored_without_sample", " sensor=%s count=%" PRIu64,
                    n, res->without_sample);
        }
        if (s->detected_gaps > 0) {
            finding(c, "detected_gap", " sensor=%s count=%" PRIu64
                    " missing=%" PRIu64, n, s->detected_gaps,
                    s->detected_missing);
        }
        if (res->time_gaps_count > 0) {
            finding(c, "time_gap", " sensor=%s count=%" PRIu64
                    " missing_estimate=%" PRIu64, n, res->time_gaps_count,
                    res->time_missing);
        }
        if (res->latency_unknown != NULL) {
            finding(c, "latency_unknown", " sensor=%s reason=%s", n,
                    res->latency_unknown);
        }
    }
    for (k = 0; k < SENSOR_COUNT; k++) {
        if (hub_log_read(r) && r->sensor[k].accepted != r->sensor[k].n_recs) {
            finding(c, "cross_check_mismatch", " sensor=%s "
                    "hub_accepted_lines=%" PRIu64 " stored=%zu",
                    sensor_names[k], r->sensor[k].accepted,
                    r->sensor[k].n_recs);
        }
    }
    for (k = SOAK_INPUT_HUB; k < SOAK_INPUT_COUNT; k++) {
        if (r->counts[k].have && r->counts[k].valid == 0) {
            finding(c, "counters_invalid", " source=%s", input_names[k]);
        }
    }
    line_start(c, "summary");
    fprintf(c->out, " findings=%" PRIu64 "\n", c->findings);
}

/* soak_report_write: see report.h. */
int soak_report_write(soak_report *r, FILE *out)
{
    report_ctx c;
    uint64_t live;
    uint64_t sim;
    int sensor;
    int err = 0;

    memset(&c, 0, sizeof c);
    c.r = r;
    c.out = out;
    c.label = data_label(r, &live, &sim);
    /* Storage is known if some was given or fed, and all of it was read. */
    c.store_known = (r->n_files > 0 || r->records + r->bad > 0) &&
                    !r->store_unlisted;
    for (sensor = 0; (size_t)sensor < r->n_files; sensor++) {
        if (r->files[sensor].err != 0) {
            c.store_known = 0;
        }
    }
    c.hub_final = r->hub_runs.exits > 0 &&
                  r->hub_runs.exits >= r->hub_runs.starts;
    /* Which times can be compared: see "Sample-to-storage latency". */
    {
        boot_state hub = hub_boot(r);
        int any_cap = 0;
        int all_match = 1;
        int cap_differs = 0;

        for (sensor = 0; sensor < SENSOR_COUNT; sensor++) {
            const sensor_state *s = &r->sensor[sensor];
            boot_state cap = capture_boot(r, sensor);

            cap_differs = cap_differs || cap == BOOT_DIFFERS;
            if (s->runs.starts + s->sample_lines + s->n_recs > 0) {
                any_cap = 1;
                all_match = all_match && cap == BOOT_MATCH;
            }
        }
        c.rebooted = r->boot_changed == 1 || hub == BOOT_DIFFERS ||
                     cap_differs;
        c.cap_boot = cap_differs ? BOOT_DIFFERS
                     : any_cap && all_match ? BOOT_MATCH : BOOT_UNKNOWN;
        for (sensor = 0; sensor < SENSOR_COUNT; sensor++) {
            if (c.rebooted) {
                c.time[sensor] = BOOT_DIFFERS;
            } else if (hub == BOOT_MATCH &&
                       capture_boot(r, sensor) == BOOT_MATCH) {
                c.time[sensor] = BOOT_MATCH;
            } else {
                c.time[sensor] = BOOT_UNKNOWN;
            }
        }
    }
    write_inputs(&c);
    write_run(&c);
    write_recorder(&c);
    write_processes(&c);
    write_program_runs(&c, "hub", &r->hub_runs, 1);
    write_program_runs(&c, "light", &r->sensor[0].runs, 0);
    write_program_runs(&c, "soil", &r->sensor[1].runs, 0);
    write_storage_and_recovery(&c);
    for (sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        write_readings(&c, sensor);
    }
    if (r->n_syncs > 0) {
        qsort(r->syncs, r->n_syncs, sizeof *r->syncs, cmp_sync_mono);
    }
    for (sensor = 0; sensor < SENSOR_COUNT && err == 0; sensor++) {
        err = write_latency(&c, sensor);
    }
    if (err != 0) {
        return err;
    }
    write_counts(&c);
    write_findings(&c, live, sim);
    if (fflush(out) != 0 || ferror(out)) {
        return EIO;
    }
    return 0;
}
