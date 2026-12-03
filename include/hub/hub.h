#ifndef HUB_HUB_H
#define HUB_HUB_H

#include "analysis/plant_analysis.h"
#include "ipc/wire.h"
#include "sensors/capture.h"
#include "storage/log_writer.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * Hub core: the one writer of the shared log. See "Hub and IPC" in
 * docs/design.md (Hub behavior, Planned shutdown, Text logs and
 * stopping); the design is the authority if the two disagree.
 *
 * This file makes no socket, clock or signal calls. The caller
 * (hub/hub_linux.h) owns the descriptors and the event loop, and passes
 * in bytes, connection events and the monotonic time. That keeps every
 * rule here testable with hand-made input.
 *
 * - Messages: each connection has its own wire_stream (ipc/wire.h). An
 *   accepted message gets the next hub-wide sequence number
 *   (writer.next_sequence) and is appended to the one shared log. Light
 *   and soil readings share that numbering.
 * - Connections: at most HUB_MAX_CONNECTIONS. The first accepted message
 *   sets a connection's sensor; only one open connection may send for
 *   each sensor (a second one is rejected as SENSOR_IN_USE). A rejected
 *   message is logged with its reason and that connection must be
 *   closed; the others keep working.
 * - Flushing: the batch is flushed when the writer's batch fills, and by
 *   hub_timers once the oldest buffered record is HUB_FLUSH_AGE_NS old,
 *   even when no readings arrive. Every successful sync logs the
 *   sequence range it saved (store_sync).
 * - Storage failure: a failed write or sync is never retried (the
 *   writer is sticky). The hub logs the error and the range that may NOT
 *   be saved, next_sequence - buffered_records through next_sequence - 1
 *   (which includes a record whose append filled the batch), closes the
 *   log, and returns HUB_STORAGE_FAILED from then on. Any other append
 *   error (a hub bug, not a disk error) is logged as a rejected record.
 * - Text log: every line starts LIVE or SIMULATED, then proc=hub, the
 *   event and mono_ns (or mono_ns=none and mono_errno at the end). A
 *   failed text log write returns HUB_LOG_FAILED, which is fatal; the
 *   caller still calls hub_close so storage is flushed and closed. Once
 *   the text log has failed, its errno and every storage result
 *   (store_error, store_sync, store_close, final_counts) are also
 *   written to h->err, so a storage loss is never left unreported.
 * - Gaps: a sensor's first source sequence on a new connection that does
 *   not follow the last one accepted for that sensor is logged as a
 *   possible_gap (docs/design.md, "Finding missing readings").
 * - hub_close logs final_counts, the heartbeat counters at shutdown.
 * - Analysis (analysis/plant_analysis.h): every accepted reading is also
 *   given to the plant analysis, which starts empty at hub_open (nothing
 *   is replayed after a restart). An "advice" line is logged with the
 *   first heartbeat, then every HUB_ADVICE_PERIOD_NS with the first
 *   heartbeat at or after each due time (so hub_wait_ns is unchanged),
 *   and once more at hub_close (trigger=close). It names every setting
 *   that is not calibrated yet (uncalibrated=...). With a failed clock
 *   read it says advice=none reason=clock_unavailable instead.
 * - No reading is ever invented: a connection that ends with bytes of an
 *   incomplete message logs and counts them as a partial message, and a
 *   connection closed for any reason other than end-of-file logs that its
 *   later readings are unknown.
 */

#define HUB_MAX_CONNECTIONS 8
#define HUB_HEARTBEAT_PERIOD_NS UINT64_C(10000000000)   /* 10 s */
#define HUB_FLUSH_AGE_NS UINT64_C(59000000000)          /* 59 s */
#define HUB_DRAIN_LIMIT_NS UINT64_C(2000000000)         /* 2 s */
#define HUB_FIRST_SEQUENCE UINT64_C(1)
#define HUB_ADVICE_PERIOD_NS UINT64_C(60000000000)      /* 60 s */
#define HUB_LOG_FILE_NAME "plant-0000000000000001.log"

typedef enum {
    HUB_OK = 0,
    HUB_CLOSE_CONNECTION,   /* this connection broke a rule: close it */
    HUB_STORAGE_FAILED,     /* fatal; logged with the unsaved range */
    HUB_LOG_FAILED,         /* fatal; the text log cannot be written */
    HUB_PROCESS_FAILED      /* fatal, from the caller: socket, clock or
                               wait failure (logged by the caller) */
} hub_status;

/* How a connection ended, for its conn_close line. */
typedef enum {
    HUB_END_EOF = 0,        /* the sender closed; nothing more can come */
    HUB_END_REJECTED,       /* the hub closed it after a bad message */
    HUB_END_READ_ERROR,     /* read() failed; errno given */
    HUB_END_DRAIN_LIMIT,    /* shutdown drain ran out of time */
    HUB_END_SHUTDOWN,       /* open at shutdown, nothing more queued */
    HUB_END_HUB_FAILED      /* the hub is stopping after a fatal error */
} hub_end_reason;

/* Counts for one sensor; "unknown" counts a connection with no sensor. */
typedef struct {
    uint64_t received;   /* complete messages */
    uint64_t accepted;   /* passed every check and appended */
    uint64_t rejected;   /* failed a check, or the append refused it */
    uint64_t partial;    /* incomplete messages discarded at close */
} hub_counts;

typedef struct {
    int in_use;
    int fd;                 /* the caller's descriptor; never used here */
    uint64_t id;            /* connection number for logs, from 1 */
    wire_stream stream;
    uint64_t accepted;      /* messages accepted on this connection */
} hub_connection;

/* A monotonic clock read: 0 and *ns, or an errno. */
typedef int (*hub_clock_fn)(void *ctx, uint64_t *ns);

/*
 * The clocks for the START record, read by the caller at startup, and an
 * optional monotonic clock (NULL: none) that hub_open reads once recovery
 * is done, so the lines after it carry the time they were written.
 */
typedef struct {
    int64_t wall_ns;
    int wall_errno;
    int64_t mono_ns;
    int mono_errno;
    capture_clock_trust trust;
    hub_clock_fn read_clock;
    void *clock_ctx;
} hub_start;

typedef struct {
    FILE *log;
    FILE *err;                   /* stderr: storage results are repeated
                                    here once the text log has failed */
    hub_clock_fn read_clock;     /* NULL: no fresh time after a sync */
    void *clock_ctx;
    int simulated;
    storage_log_writer writer;
    hub_connection conns[HUB_MAX_CONNECTIONS];
    uint64_t connections_opened;
    hub_counts light;
    hub_counts soil;
    hub_counts unknown;
    uint64_t stored_through;     /* last sequence a successful sync saved */
    uint32_t last_source[3];     /* by record type: last accepted source
                                    sequence, across connections */
    int seen_sensor[3];          /* by record type: any accepted yet */
    uint64_t now_ns;             /* the caller's latest monotonic time */
    int now_errno;               /* nonzero: that clock read failed */
    uint64_t next_heartbeat_ns;
    int storage_failed;
    int log_failed;
    plant_analysis analysis;     /* empty at every hub_open */
    int analysis_ok;             /* 0: init refused; no advice lines */
    uint64_t next_advice_ns;
} hub;

/*
 * hub_open: recover dir_path/file_name (HUB_LOG_FILE_NAME, with
 * STORAGE_LOG_SIMULATED_PREFIX when simulated; storage/recovery.h) and
 * log a store_recovery line, then open it at the recovered next sequence
 * (HUB_FIRST_SEQUENCE for a new file), append and flush a START record,
 * and log the first heartbeat. A recovery refusal leaves the file as it
 * was and fails the open. sys is the writer's syscall table (NULL: the
 * real one; tests pass a fake). Returns
 * HUB_OK, HUB_STORAGE_FAILED (logged; the log is closed) or
 * HUB_LOG_FAILED. log must outlive the hub.
 */
hub_status hub_open(hub *h, FILE *log, const char *dir_path, int simulated,
                    const hub_start *start,
                    const struct storage_log_sys *sys);

/*
 * hub_set_clock: after each successful sync, read the monotonic clock
 * with fn, so the store_sync line carries the time right after the
 * fdatasync (docs/design.md, "Sample-to-storage latency").
 */
void hub_set_clock(hub *h, hub_clock_fn fn, void *ctx);

/* hub_log_file_name: this mode's log file name. */
const char *hub_log_file_name(int simulated);

/*
 * hub_set_time: the monotonic time for the next calls, or err nonzero
 * when the read failed (lines then print mono_ns=none and the errno).
 */
void hub_set_time(hub *h, uint64_t mono_ns, int err);

/*
 * hub_connection_open: take a slot for a new connection on fd and log it.
 * *slot is the slot, or -1 when HUB_MAX_CONNECTIONS are open (logged as
 * conn_refused; the caller closes fd).
 */
hub_status hub_connection_open(hub *h, int fd, int *slot);

/*
 * hub_connection_data: bytes read from slot's connection. Each complete
 * message is checked and appended. Returns HUB_OK, HUB_CLOSE_CONNECTION
 * (a message was rejected and logged; call hub_connection_end with
 * HUB_END_REJECTED), or a fatal status.
 */
hub_status hub_connection_data(hub *h, int slot, const uint8_t *data,
                               size_t len);

/*
 * hub_connection_end: log how slot's connection ended (with any partial
 * message, and whether later readings are unknown) and free the slot.
 * os_errno is for HUB_END_READ_ERROR, else 0. The caller closes the fd.
 */
hub_status hub_connection_end(hub *h, int slot, hub_end_reason reason,
                              int os_errno);

/*
 * hub_timers: at the current time, log a heartbeat if one is due and
 * flush the batch if its oldest record is HUB_FLUSH_AGE_NS old. With a
 * failed clock read nothing is due.
 */
hub_status hub_timers(hub *h);

/*
 * hub_wait_ns: nanoseconds from the current time until hub_timers has
 * work (the next heartbeat or flush), 0 if already due.
 */
uint64_t hub_wait_ns(const hub *h);

/*
 * hub_close: flush and close the log (unless storage already failed),
 * logging the saved range, or the error and the unsaved range. Open
 * connections must be ended first. Returns HUB_OK, HUB_STORAGE_FAILED
 * (also when storage had failed earlier) or HUB_LOG_FAILED.
 */
hub_status hub_close(hub *h);

/*
 * hub_logf: one text log line, "LIVE|SIMULATED proc=hub event=<event>
 * mono_ns=<time>", then the printf-style fields (each starting with a
 * space). Usable before hub_open once h->log, h->simulated and the time
 * (hub_set_time) are set, for the caller's own events.
 */
hub_status hub_logf(hub *h, const char *event, const char *fields, ...);

/* hub_open_connections: how many slots are in use. */
size_t hub_open_connections(const hub *h);

/* hub_status_name, hub_end_reason_name: stable text for logs. */
const char *hub_status_name(hub_status s);
const char *hub_end_reason_name(hub_end_reason r);

#endif
