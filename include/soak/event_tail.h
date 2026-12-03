#ifndef SOAK_EVENT_TAIL_H
#define SOAK_EVENT_TAIL_H

#include "soak/kv.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Cumulative event counts from one program's text log (hub or capture).
 * The recorder reads only the new bytes of the log at each sample and feeds
 * them here; nothing here opens a file.
 *
 * Two kinds of totals, both kept for the whole soak:
 * - Lines: how many complete lines carried each "event=<name>", plus the
 *   LIVE / SIMULATED / unlabeled split. These do not reset when the
 *   program restarts, because the log file is appended to.
 * - Process counters: the program's own counters (the hub's heartbeat and
 *   final_counts lines, capture's hub_counts lines) reset at each restart.
 *   The total of a counter is the sum of the last value logged in each
 *   earlier run plus the current run's last value. A run starts at the
 *   program's start event (hub: store_open, capture: hub_sink_open).
 *   Anything counted after a run's last logged line (for example before a
 *   SIGKILL) is not in it, so with one writer the total is a lower bound.
 *   That holds only while the log has one writer. A counter that goes
 *   down without a start event (unexpected_resets), or a duplicate process
 *   seen by the recorder (soak_tail_mark_duplicate), means two writers may
 *   be interleaving: nothing is banked for it, and the totals are marked
 *   not valid for the rest of the soak (soak_tail_counters_valid).
 *   The line counts stay valid in both cases.
 *
 * The log must be appended to (">>"), never rewritten: a log that is
 * replaced or cut is read again from byte 0, so lines that survive in the
 * new file are counted twice.
 */

#define SOAK_TAIL_LINE_CAP 2048          /* longer lines are counted as long */
#define SOAK_TAIL_EVENT_MAX 48           /* distinct event names per log */
#define SOAK_TAIL_EVENT_NAME_CAP SOAK_KV_EVENT_CAP   /* name + NUL */
#define SOAK_TAIL_COUNTER_MAX 12

typedef enum soak_source {
    SOAK_SOURCE_HUB = 0,
    SOAK_SOURCE_LIGHT,
    SOAK_SOURCE_SOIL,
    SOAK_SOURCE_COUNT
} soak_source;

typedef struct soak_event_total {
    char name[SOAK_TAIL_EVENT_NAME_CAP];
    uint64_t lines;
} soak_event_total;

typedef struct soak_tail {
    soak_source source;
    uint64_t offset_bytes;       /* bytes of the file fed so far */
    char partial[SOAK_TAIL_LINE_CAP];
    size_t partial_len;          /* an unfinished last line, held */
    int skipping;                /* inside a line longer than the cap */

    uint64_t lines;              /* complete lines, including long ones */
    uint64_t live_lines;         /* first word LIVE */
    uint64_t simulated_lines;    /* first word SIMULATED */
    uint64_t unlabeled_lines;    /* neither */
    uint64_t long_lines;         /* over the cap: not parsed */
    uint64_t no_event_lines;     /* no valid event=<name> */
    uint64_t other_event_lines;  /* a new name after the table filled */
    uint64_t truncations;        /* the file got shorter */
    soak_event_total events[SOAK_TAIL_EVENT_MAX];
    size_t n_events;

    uint64_t runs;               /* start events seen */
    uint64_t counter_lines;
    uint64_t unexpected_resets;  /* a counter went down, no start event */
    uint64_t duplicate_writers;  /* samples that saw two such processes */
    uint64_t missing_counter_values;   /* a key absent or not a number */
    uint64_t counter_base[SOAK_TAIL_COUNTER_MAX];
    uint64_t counter_last[SOAK_TAIL_COUNTER_MAX];
} soak_tail;

/* soak_tail_init: zero totals for one source's log. */
void soak_tail_init(soak_tail *t, soak_source source);

/* soak_tail_feed: count the complete lines in buf and hold the rest. */
void soak_tail_feed(soak_tail *t, const char *buf, size_t len);

/*
 * soak_tail_truncated: the file is now shorter than offset_bytes (it was
 * replaced or cut). Totals are kept, the held partial line is dropped, and
 * reading starts again at byte 0.
 */
void soak_tail_truncated(soak_tail *t);

/* soak_tail_mark_duplicate: the recorder saw two processes that may
 * both write this log; the counter totals are no longer valid. */
void soak_tail_mark_duplicate(soak_tail *t);

/* soak_tail_counters_valid: nonzero while the counter totals can be
 * trusted as a lower bound (no unexpected reset, no duplicate writer). */
int soak_tail_counters_valid(const soak_tail *t);

/* soak_tail_event_lines: lines with that event name so far (0 if none). */
uint64_t soak_tail_event_lines(const soak_tail *t, const char *name);

/* soak_tail_counter_count: how many process counters the source has. */
size_t soak_tail_counter_count(soak_source source);

/* soak_tail_counter_name: the log key of counter i of the source. */
const char *soak_tail_counter_name(soak_source source, size_t i);

/* soak_tail_counter_total: earlier runs' last values plus this run's. */
uint64_t soak_tail_counter_total(const soak_tail *t, size_t i);

/* soak_source_name: "hub", "light" or "soil". */
const char *soak_source_name(soak_source source);

#endif
