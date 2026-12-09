/*
 * src/soak/event_tail.c: Event counting for one text log: line totals per
 * event and label, and the program's own counters across restarts. Fed byte
 * chunks by the recorder; keeps a partial last line between feeds. Rules:
 * soak/event_tail.h.
 */

#include "soak/event_tail.h"
#include "soak/kv.h"

#include <string.h>

/* What each source's process counters are and when a run starts. */
typedef struct source_spec {
    const char *name;
    const char *start_event;            /* the first line of a run */
    const char *counter_events[2];      /* lines that carry the counters */
    const char *counters[SOAK_TAIL_COUNTER_MAX];
    size_t n_counters;
} source_spec;

/* The hub's heartbeat and final_counts lines (hub.c log_counts); gauges
 * such as buffered or next_sequence are left out, since they go down. */
#define HUB_COUNTERS                                                     \
    { "light_received", "light_accepted", "light_rejected",              \
      "light_partial", "soil_received", "soil_accepted", "soil_rejected", \
      "soil_partial", "unknown_received", "unknown_rejected",            \
      "unknown_partial", NULL }, 11

/* capture's hub_counts lines (capture_socket.c counts_fields). */
#define CAPTURE_COUNTERS                                                 \
    { "sampled", "socket_accepted", "dropped", "connects",               \
      "connect_failures", "resends", NULL, NULL, NULL, NULL, NULL, NULL }, 6

static const source_spec specs[SOAK_SOURCE_COUNT] = {
    { "hub", "store_open", { "heartbeat", "final_counts" }, HUB_COUNTERS },
    { "light", "hub_sink_open", { "hub_counts", NULL }, CAPTURE_COUNTERS },
    { "soil", "hub_sink_open", { "hub_counts", NULL }, CAPTURE_COUNTERS },
};

/* soak_tail_init: see event_tail.h. */
void soak_tail_init(soak_tail *t, soak_source source)
{
    memset(t, 0, sizeof *t);
    t->source = source;
}

/* new_run: a start event or a counter reset: bank the last values. */
static void new_run(soak_tail *t)
{
    size_t i;

    for (i = 0; i < SOAK_TAIL_COUNTER_MAX; i++) {
        t->counter_base[i] += t->counter_last[i];
        t->counter_last[i] = 0;
    }
}

/* take_counters: the process counters of one counters line. */
static void take_counters(soak_tail *t, const char *line, size_t len)
{
    const source_spec *spec = &specs[t->source];
    uint64_t value[SOAK_TAIL_COUNTER_MAX];
    int have[SOAK_TAIL_COUNTER_MAX];
    int went_down = 0;
    size_t i;

    t->counter_lines++;
    for (i = 0; i < spec->n_counters; i++) {
        have[i] = soak_kv_u64(line, len, spec->counters[i], &value[i]) ==
                  SOAK_KV_OK;
        if (!have[i]) {
            t->missing_counter_values++;
        } else if (value[i] < t->counter_last[i]) {
            went_down = 1;
        }
    }
    if (went_down) {
        /* Not banked: with two interleaved writers every alternation
         * would look like a reset and be added again. */
        t->unexpected_resets++;
    }
    for (i = 0; i < spec->n_counters; i++) {
        if (have[i]) {
            t->counter_last[i] = value[i];
        }
    }
}

/* count_event: add one line to its event's total. */
static void count_event(soak_tail *t, const char *name)
{
    size_t i;

    for (i = 0; i < t->n_events; i++) {
        if (strcmp(t->events[i].name, name) == 0) {
            t->events[i].lines++;
            return;
        }
    }
    if (t->n_events == SOAK_TAIL_EVENT_MAX) {
        t->other_event_lines++;
        return;
    }
    memcpy(t->events[t->n_events].name, name, strlen(name) + 1);
    t->events[t->n_events].lines = 1;
    t->n_events++;
}

/* count_line: one complete line (without its newline). */
static void count_line(soak_tail *t, const char *line, size_t len)
{
    const source_spec *spec = &specs[t->source];
    char name[SOAK_KV_EVENT_CAP];

    t->lines++;
    switch (soak_kv_label_of(line, len)) {
    case SOAK_KV_LABEL_LIVE: t->live_lines++; break;
    case SOAK_KV_LABEL_SIMULATED: t->simulated_lines++; break;
    case SOAK_KV_LABEL_NONE: t->unlabeled_lines++; break;
    }
    if (!soak_kv_event(line, len, name)) {
        t->no_event_lines++;
        return;
    }
    count_event(t, name);
    if (strcmp(name, spec->start_event) == 0) {
        t->runs++;
        new_run(t);
    } else if (strcmp(name, spec->counter_events[0]) == 0 ||
               (spec->counter_events[1] != NULL &&
                strcmp(name, spec->counter_events[1]) == 0)) {
        take_counters(t, line, len);
    }
}

/* soak_tail_feed: see event_tail.h. */
void soak_tail_feed(soak_tail *t, const char *buf, size_t len)
{
    const char *p = buf;
    const char *end = buf + len;

    t->offset_bytes += len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl != NULL ? (size_t)(nl - p) : (size_t)(end - p);

        if (!t->skipping && t->partial_len + n < SOAK_TAIL_LINE_CAP) {
            memcpy(t->partial + t->partial_len, p, n);
            t->partial_len += n;
        } else {
            t->skipping = 1;             /* too long: count, do not parse */
            t->partial_len = 0;
        }
        if (nl == NULL) {
            break;                       /* held for the next read */
        }
        if (t->skipping) {
            t->lines++;
            t->long_lines++;
            t->skipping = 0;
        } else {
            count_line(t, t->partial, t->partial_len);
        }
        t->partial_len = 0;
        p = nl + 1;
    }
}

/* soak_tail_truncated: see event_tail.h. */
void soak_tail_truncated(soak_tail *t)
{
    t->truncations++;
    t->offset_bytes = 0;
    t->partial_len = 0;
    t->skipping = 0;
}

/* soak_tail_mark_duplicate: see event_tail.h. */
void soak_tail_mark_duplicate(soak_tail *t)
{
    t->duplicate_writers++;
}

/* soak_tail_counters_valid: see event_tail.h. */
int soak_tail_counters_valid(const soak_tail *t)
{
    return t->unexpected_resets == 0 && t->duplicate_writers == 0;
}

/* soak_tail_event_lines: see event_tail.h. */
uint64_t soak_tail_event_lines(const soak_tail *t, const char *name)
{
    size_t i;

    for (i = 0; i < t->n_events; i++) {
        if (strcmp(t->events[i].name, name) == 0) {
            return t->events[i].lines;
        }
    }
    return 0;
}

/* soak_tail_counter_count: see event_tail.h. */
size_t soak_tail_counter_count(soak_source source)
{
    return specs[source].n_counters;
}

/* soak_tail_counter_name: see event_tail.h. */
const char *soak_tail_counter_name(soak_source source, size_t i)
{
    return specs[source].counters[i];
}

/* soak_tail_counter_total: see event_tail.h. */
uint64_t soak_tail_counter_total(const soak_tail *t, size_t i)
{
    return t->counter_base[i] + t->counter_last[i];
}

/* soak_source_name: see event_tail.h. */
const char *soak_source_name(soak_source source)
{
    return specs[source].name;
}
