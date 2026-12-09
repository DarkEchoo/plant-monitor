/*
 * src/hub/hub.c: Hub core: checks each wire v1 message (ipc/wire.h), assigns
 * the storage sequence, batches records into the log writer
 * (storage/log_writer.h), feeds accepted readings to the analysis
 * (analysis/plant_analysis.h), and writes the hub's text log lines. No
 * socket, clock or signal calls: bytes, connection events and times come from
 * hub_linux.c. Contract: hub/hub.h.
 */

#include "hub/hub.h"

#include "sensors/seesaw_soil.h"
#include "storage/capture_record.h"
#include "../storage/log_writer_sys.h"

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <string.h>

/* ---- names ---- */

/* label: the prefix every line starts with. */
static const char *label(const hub *h)
{
    return h->simulated ? "SIMULATED" : "LIVE";
}

/* status_name: stable text for a storage_log_status. */
static const char *status_name(storage_log_status status)
{
    switch (status) {
    case STORAGE_LOG_OK: return "OK";
    case STORAGE_LOG_ARGUMENT: return "ARGUMENT";
    case STORAGE_LOG_NOT_OPEN: return "NOT_OPEN";
    case STORAGE_LOG_MISALIGNED: return "MISALIGNED";
    case STORAGE_LOG_BAD_RECORD: return "BAD_RECORD";
    case STORAGE_LOG_SIMULATED_MISMATCH: return "SIMULATED_MISMATCH";
    case STORAGE_LOG_SEQUENCE: return "SEQUENCE";
    case STORAGE_LOG_OS_ERROR: return "OS_ERROR";
    case STORAGE_LOG_FAILED: return "FAILED";
    case STORAGE_LOG_ALREADY_OPEN: return "ALREADY_OPEN";
    case STORAGE_LOG_BAD_TAIL: return "BAD_TAIL";
    case STORAGE_LOG_OUT_OF_PLACE: return "OUT_OF_PLACE";
    case STORAGE_LOG_NO_VALID_RECORD: return "NO_VALID_RECORD";
    case STORAGE_LOG_DAMAGE_TOO_LONG: return "DAMAGE_TOO_LONG";
    default: return "UNKNOWN";
    }
}

/* stage_name: stable text for a storage_log_stage. */
static const char *stage_name(storage_log_stage stage)
{
    switch (stage) {
    case STORAGE_LOG_STAGE_NONE: return "NONE";
    case STORAGE_LOG_STAGE_OPEN_DIR: return "OPEN_DIR";
    case STORAGE_LOG_STAGE_OPEN_FILE: return "OPEN_FILE";
    case STORAGE_LOG_STAGE_STAT: return "STAT";
    case STORAGE_LOG_STAGE_SYNC_DIR: return "SYNC_DIR";
    case STORAGE_LOG_STAGE_CLOSE_DIR: return "CLOSE_DIR";
    case STORAGE_LOG_STAGE_WRITE: return "WRITE";
    case STORAGE_LOG_STAGE_SYNC: return "SYNC";
    case STORAGE_LOG_STAGE_CLOSE_FILE: return "CLOSE_FILE";
    case STORAGE_LOG_STAGE_READ_TAIL: return "READ_TAIL";
    case STORAGE_LOG_STAGE_READ: return "READ";
    case STORAGE_LOG_STAGE_TRUNCATE: return "TRUNCATE";
    default: return "UNKNOWN";
    }
}

/* sensor_name: a record type as a sensor name; 0 is "unknown". */
static const char *sensor_name(uint8_t record_type)
{
    switch (record_type) {
    case STORAGE_RECORD_TYPE_LIGHT: return "light";
    case STORAGE_RECORD_TYPE_SOIL: return "soil";
    default: return "unknown";
    }
}

/* hub_status_name: see hub.h. */
const char *hub_status_name(hub_status s)
{
    switch (s) {
    case HUB_OK: return "OK";
    case HUB_CLOSE_CONNECTION: return "CLOSE_CONNECTION";
    case HUB_STORAGE_FAILED: return "STORAGE_FAILED";
    case HUB_LOG_FAILED: return "LOG_FAILED";
    case HUB_PROCESS_FAILED: return "PROCESS_FAILED";
    }
    return "UNKNOWN";
}

/* hub_end_reason_name: see hub.h. */
const char *hub_end_reason_name(hub_end_reason r)
{
    switch (r) {
    case HUB_END_EOF: return "EOF";
    case HUB_END_REJECTED: return "REJECTED";
    case HUB_END_READ_ERROR: return "READ_ERROR";
    case HUB_END_DRAIN_LIMIT: return "DRAIN_LIMIT";
    case HUB_END_SHUTDOWN: return "SHUTDOWN";
    case HUB_END_HUB_FAILED: return "HUB_FAILED";
    }
    return "UNKNOWN";
}

/* hub_log_file_name: see hub.h. */
const char *hub_log_file_name(int simulated)
{
    return simulated ? STORAGE_LOG_SIMULATED_PREFIX HUB_LOG_FILE_NAME
                     : HUB_LOG_FILE_NAME;
}

/* ---- text log ---- */

#define FIELDS_CAP 1024   /* one line's fields; longer is cut, not lost */

/* line_start: LIVE|SIMULATED, proc=hub, the event and the time. */
static void line_start(const hub *h, const char *event)
{
    fprintf(h->log, "%s proc=hub event=%s", label(h), event);
    if (h->now_errno == 0) {
        fprintf(h->log, " mono_ns=%" PRIu64, h->now_ns);
    } else {
        fputs(" mono_ns=none", h->log);
    }
}

/*
 * line_end: the clock error (if any), the newline, and a flush. A failed
 * write is sticky (log_failed) and returns HUB_LOG_FAILED.
 */
static hub_status line_end(hub *h)
{
    if (h->now_errno != 0) {
        fprintf(h->log, " mono_errno=%d", h->now_errno);
    }
    fputc('\n', h->log);
    errno = 0;
    if (fflush(h->log) != 0 || ferror(h->log)) {
        if (!h->log_failed && h->err != NULL) {
            /* Said once: from now on storage results go to h->err too. */
            (void)fprintf(h->err, "%s proc=hub event=text_log_failed "
                          "errno=%d\n", label(h), errno);
        }
        h->log_failed = 1;
    }
    return h->log_failed ? HUB_LOG_FAILED : HUB_OK;
}

/*
 * emit: one line with preformatted fields. An important line (a storage
 * result) is repeated on h->err once the text log has failed, so a
 * storage loss is still reported somewhere.
 */
static hub_status emit(hub *h, const char *event, int important,
                       const char *fields)
{
    hub_status st;

    line_start(h, event);
    fputs(fields, h->log);
    st = line_end(h);
    if (important && h->log_failed && h->err != NULL) {
        (void)fprintf(h->err, "%s proc=hub event=%s", label(h), event);
        if (h->now_errno == 0) {
            (void)fprintf(h->err, " mono_ns=%" PRIu64, h->now_ns);
        } else {
            (void)fputs(" mono_ns=none", h->err);
        }
        (void)fprintf(h->err, "%s\n", fields);
        (void)fflush(h->err);
    }
    return st;
}

/* hub_logf: see hub.h. */
hub_status hub_logf(hub *h, const char *event, const char *fields, ...)
{
    char buf[FIELDS_CAP];
    va_list ap;

    va_start(ap, fields);
    (void)vsnprintf(buf, sizeof buf, fields, ap);
    va_end(ap);
    return emit(h, event, 0, buf);
}

/* worse: the more serious of two statuses (fatal beats the rest). */
static hub_status worse(hub_status a, hub_status b)
{
    if (a == HUB_STORAGE_FAILED || b == HUB_STORAGE_FAILED) {
        return HUB_STORAGE_FAILED;
    }
    if (a == HUB_LOG_FAILED || b == HUB_LOG_FAILED) {
        return HUB_LOG_FAILED;
    }
    return a != HUB_OK ? a : b;
}

/* counts_for: the counters for a record type (0: unknown). */
static hub_counts *counts_for(hub *h, uint8_t record_type)
{
    switch (record_type) {
    case STORAGE_RECORD_TYPE_LIGHT: return &h->light;
    case STORAGE_RECORD_TYPE_SOIL: return &h->soil;
    default: return &h->unknown;
    }
}

/* ---- storage ---- */

/*
 * log_synced: a store_sync line for a range a successful sync saved,
 * with the time read right after that sync when a clock is set.
 */
static hub_status log_synced(hub *h, uint64_t first, uint64_t last,
                             const char *reason)
{
    char buf[FIELDS_CAP];

    if (h->read_clock != NULL) {
        uint64_t ns = 0;
        int err = h->read_clock(h->clock_ctx, &ns);

        hub_set_time(h, ns, err);
    }
    h->stored_through = last;
    (void)snprintf(buf, sizeof buf, " first_sequence=%" PRIu64
                   " last_sequence=%" PRIu64 " records=%" PRIu64
                   " reason=%s", first, last, last - first + 1, reason);
    return emit(h, "store_sync", 1, buf);
}

/*
 * after_write: if a write left the batch empty, it was saved: log the
 * range from stored_through + 1 to next_sequence - 1.
 */
static hub_status after_write(hub *h, const char *reason)
{
    uint64_t last = h->writer.next_sequence - 1;

    if (h->writer.buffered_records != 0 || last <= h->stored_through) {
        return HUB_OK;
    }
    return log_synced(h, h->stored_through + 1, last, reason);
}

/*
 * storage_failed: log a failed storage operation with what is saved and
 * what may not be, close the log (the writer never retries), and make
 * every later call return HUB_STORAGE_FAILED. The unsaved range is every
 * record the writer still counts as buffered: on a failed write or sync
 * it keeps them, and next_sequence has already passed them.
 */
static hub_status storage_failed(hub *h, const char *op,
                                 storage_log_result r,
                                 const storage_record *rec)
{
    uint64_t unsaved = h->writer.buffered_records;
    uint64_t next = h->writer.next_sequence;
    char buf[FIELDS_CAP];
    size_t n;

    n = (size_t)snprintf(buf, sizeof buf, " op=%s result=%s stage=%s"
                         " errno=%d", op, status_name(r.status),
                         stage_name(r.stage), r.os_errno);
    if (r.os_errno != 0 && n < sizeof buf) {
        n += (size_t)snprintf(buf + n, sizeof buf - n, " errno_text=\"%s\"",
                              strerror(r.os_errno));
    }
    if (n < sizeof buf) {
        n += (size_t)snprintf(buf + n, sizeof buf - n,
                              " stored_through=%" PRIu64, h->stored_through);
    }
    if (n < sizeof buf && unsaved == 0) {
        n += (size_t)snprintf(buf + n, sizeof buf - n, " unsaved=none");
    } else if (n < sizeof buf) {
        n += (size_t)snprintf(buf + n, sizeof buf - n,
                              " unsaved_first=%" PRIu64 " unsaved_last=%"
                              PRIu64 " unsaved_records=%" PRIu64,
                              next - unsaved, next - 1, unsaved);
    }
    if (rec != NULL && n < sizeof buf) {
        /* The record this append was for: its sequence is in the
         * unsaved range, and it has no accepted line. */
        (void)snprintf(buf + n, sizeof buf - n, " record_sequence=%" PRIu64
                       " record_sensor=%s record_source_sequence=%" PRIu32,
                       rec->sequence, sensor_name(rec->record_type),
                       rec->source_sequence);
    }
    (void)emit(h, "store_error", 1, buf);
    if (h->writer.is_open) {
        /* Closes the fd; a failed writer is not flushed again. */
        (void)storage_log_close(&h->writer);
    }
    h->storage_failed = 1;
    return HUB_STORAGE_FAILED;
}

/* opt_u64: N, or "none" when have is 0, into buf. */
static const char *opt_u64(char *buf, size_t size, int have, uint64_t v)
{
    if (!have) {
        return "none";
    }
    (void)snprintf(buf, size, "%" PRIu64, v);
    return buf;
}

/*
 * log_recovery: one store_recovery line with the result and everything
 * recovery found (docs/design.md, "Recovery" step 5), also on refusal.
 */
static hub_status log_recovery(hub *h, const char *name,
                               storage_log_result r,
                               const storage_recovery_report *rep)
{
    char skipped[24];
    char damaged[24];
    char last[24];
    char next[24];
    char buf[FIELDS_CAP];
    size_t n;
    int ok = r.status == STORAGE_LOG_OK;
    /* Only a finished scan knows where the damaged end starts; a scan
     * stopped by a refused record or an error found none. */
    int scanned = ok || r.status == STORAGE_LOG_DAMAGE_TOO_LONG ||
                  r.status == STORAGE_LOG_NO_VALID_RECORD;

    n = (size_t)snprintf(
        buf, sizeof buf,
        " file=%s result=%s stage=%s errno=%d size_bytes=%" PRIu64
        " valid_records=%" PRIu64 " skipped_records=%" PRIu64
        " first_skipped_offset=%s damaged_end_offset=%s removed_bytes=%"
        PRIu64 " last_valid_sequence=%s next_sequence=%s",
        name, status_name(r.status), stage_name(r.stage), r.os_errno,
        rep->size_bytes, rep->valid_records, rep->skipped_records,
        opt_u64(skipped, sizeof skipped, rep->skipped_records > 0,
                rep->first_skipped_offset_bytes),
        opt_u64(damaged, sizeof damaged,
                scanned && rep->kept_bytes < rep->size_bytes,
                rep->kept_bytes),
        rep->removed_bytes,
        opt_u64(last, sizeof last, rep->valid_records > 0,
                rep->last_valid_sequence),
        opt_u64(next, sizeof next, ok, rep->next_sequence));
    if (n < sizeof buf && (r.status == STORAGE_LOG_BAD_RECORD ||
                           r.status == STORAGE_LOG_SIMULATED_MISMATCH ||
                           r.status == STORAGE_LOG_OUT_OF_PLACE)) {
        (void)snprintf(buf + n, sizeof buf - n, " refused_offset=%" PRIu64,
                       rep->refused_offset_bytes);
    }
    return emit(h, "store_recovery", 1, buf);
}

/* hub_open: see hub.h. */
hub_status hub_open(hub *h, FILE *log, const char *dir_path, int simulated,
                    const hub_start *start,
                    const struct storage_log_sys *sys)
{
    const char *name = hub_log_file_name(simulated);
    storage_recovery_report rep;
    storage_record rec;
    storage_log_result r;
    uint64_t first;
    hub_status st;

    memset(h, 0, sizeof *h);
    h->log = log;
    h->err = stderr;
    h->simulated = simulated != 0;
    h->writer.fd = -1;
    hub_set_time(h, start->mono_ns >= 0 ? (uint64_t)start->mono_ns : 0,
                 start->mono_errno != 0 ? start->mono_errno
                 : start->mono_ns < 0 ? ERANGE : 0);
    h->next_heartbeat_ns = h->now_ns;
    h->next_advice_ns = h->now_ns;
    /* The analysis starts empty on every open: a restart replays nothing.
     * The defaults are constants, so a refusal is a build error; it is
     * still logged, and the hub then runs without advice lines. */
    h->analysis_ok =
        plant_analysis_init(&h->analysis, NULL) == PLANT_ANALYSIS_OK;
    if (!h->analysis_ok) {
        (void)emit(h, "analysis_error", 0, " reason=BAD_CONFIG");
    }

    /* Recovery first: it leaves a file the writer accepts, synced, and
     * says where numbering continues. */
    memset(&rep, 0, sizeof rep);
    r = sys != NULL ? storage_log_recover_sys(dir_path, name,
                                              HUB_FIRST_SEQUENCE,
                                              h->simulated, &rep, sys)
                    : storage_log_recover(dir_path, name, HUB_FIRST_SEQUENCE,
                                          h->simulated, &rep);
    if (start->read_clock != NULL) {
        /* Recovery can take seconds on a long log: never stamp the
         * lines after it with the time read before it. */
        uint64_t ns = 0;
        int err = start->read_clock(start->clock_ctx, &ns);

        hub_set_time(h, ns, err);
    }
    st = log_recovery(h, name, r, &rep);
    if (r.status != STORAGE_LOG_OK) {
        return worse(st, storage_failed(h, "recover", r, NULL));
    }
    first = rep.next_sequence;
    h->stored_through = first - 1;   /* recovery synced all before it */

    r = sys != NULL ? storage_log_open_sys(&h->writer, dir_path, name,
                                           first, h->simulated, sys)
                    : storage_log_open(&h->writer, dir_path, name, first,
                                       h->simulated);
    if (r.status != STORAGE_LOG_OK) {
        return worse(st, storage_failed(h, "open", r, NULL));
    }
    line_start(h, "store_open");
    fprintf(h->log, " dir=%s file=%s first_sequence=%" PRIu64, dir_path,
            name, first);
    st = worse(st, line_end(h));

    storage_record_start(first, h->simulated, start->wall_ns,
                         start->wall_errno, start->mono_ns,
                         start->mono_errno, start->trust, &rec);
    r = storage_log_append(&h->writer, &rec, h->now_ns);
    if (r.status == STORAGE_LOG_OK) {
        r = storage_log_flush(&h->writer);
    }
    if (r.status != STORAGE_LOG_OK) {
        return worse(st, storage_failed(h, "start", r, NULL));
    }
    st = worse(st, after_write(h, "start"));
    return worse(st, hub_timers(h));   /* the first heartbeat */
}

/* hub_set_clock: see hub.h. */
void hub_set_clock(hub *h, hub_clock_fn fn, void *ctx)
{
    h->read_clock = fn;
    h->clock_ctx = ctx;
}

/* hub_set_time: see hub.h. */
void hub_set_time(hub *h, uint64_t mono_ns, int err)
{
    h->now_errno = err;
    h->now_ns = err == 0 ? mono_ns : 0;
}

/* ---- connections ---- */

/* hub_open_connections: see hub.h. */
size_t hub_open_connections(const hub *h)
{
    size_t n = 0;
    size_t i;

    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        n += h->conns[i].in_use != 0;
    }
    return n;
}

/* hub_connection_open: see hub.h. */
hub_status hub_connection_open(hub *h, int fd, int *slot)
{
    int i;

    *slot = -1;
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        if (!h->conns[i].in_use) {
            break;
        }
    }
    if (i == HUB_MAX_CONNECTIONS) {
        line_start(h, "conn_refused");
        fprintf(h->log, " reason=limit open=%d limit=%d unread=unknown",
                HUB_MAX_CONNECTIONS, HUB_MAX_CONNECTIONS);
        return line_end(h);
    }
    memset(&h->conns[i], 0, sizeof h->conns[i]);
    h->conns[i].in_use = 1;
    h->conns[i].fd = fd;
    h->conns[i].id = ++h->connections_opened;
    wire_stream_init(&h->conns[i].stream, h->simulated);
    *slot = i;
    line_start(h, "conn_open");
    fprintf(h->log, " conn=%" PRIu64 " fd=%d slot=%d open=%zu",
            h->conns[i].id, fd, i, hub_open_connections(h));
    return line_end(h);
}

/* sensor_taken: another open connection already sends for this sensor. */
static int sensor_taken(const hub *h, int slot, uint8_t record_type)
{
    int i;

    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        const hub_connection *c = &h->conns[i];

        if (i != slot && c->in_use && c->accepted > 0 &&
            c->stream.record_type == record_type) {
            return 1;
        }
    }
    return 0;
}

/* log_rejected: one line for a rejected message on c. */
static hub_status log_rejected(hub *h, const hub_connection *c,
                               uint8_t sensor, const char *reason)
{
    line_start(h, "rejected");
    fprintf(h->log, " conn=%" PRIu64 " sensor=%s reason=%s", c->id,
            sensor_name(sensor), reason);
    return line_end(h);
}

/*
 * accept_record: number *rec, append it, and log it. Returns HUB_OK,
 * HUB_CLOSE_CONNECTION (SENSOR_IN_USE), HUB_STORAGE_FAILED, or
 * HUB_LOG_FAILED. A non-fatal append error is a rejected record.
 */
static hub_status accept_record(hub *h, int slot, storage_record *rec)
{
    hub_connection *c = &h->conns[slot];
    hub_counts *n = counts_for(h, rec->record_type);
    storage_log_result r;
    hub_status st = HUB_OK;

    n->received++;
    if (c->accepted == 0 && sensor_taken(h, slot, rec->record_type)) {
        n->rejected++;
        return worse(HUB_CLOSE_CONNECTION,
                     log_rejected(h, c, rec->record_type, "SENSOR_IN_USE"));
    }
    if (c->accepted == 0) {
        uint8_t t = rec->record_type;

        line_start(h, "conn_sensor");
        fprintf(h->log, " conn=%" PRIu64 " sensor=%s"
                " first_source_sequence=%" PRIu32, c->id, sensor_name(t),
                rec->source_sequence);
        st = line_end(h);
        /* Only a number that follows the last one proves no reading was
         * lost between connections; anything else is a possible gap
         * (a restart, or readings dropped while disconnected). */
        if (h->seen_sensor[t] &&
            rec->source_sequence - 1u != h->last_source[t]) {
            line_start(h, "possible_gap");
            fprintf(h->log, " sensor=%s conn=%" PRIu64
                    " previous_last_source_sequence=%" PRIu32
                    " first_source_sequence=%" PRIu32, sensor_name(t),
                    c->id, h->last_source[t], rec->source_sequence);
            st = worse(st, line_end(h));
        }
    }

    rec->sequence = h->writer.next_sequence;
    r = storage_log_append(&h->writer, rec, h->now_ns);
    if (r.status == STORAGE_LOG_OS_ERROR || r.status == STORAGE_LOG_FAILED) {
        return storage_failed(h, "append", r, rec);
    }
    if (r.status != STORAGE_LOG_OK) {
        /* Not a disk error: the writer refused this record. */
        char reason[48];

        n->rejected++;
        (void)snprintf(reason, sizeof reason, "STORE_%s",
                       status_name(r.status));
        return worse(st, log_rejected(h, c, rec->record_type, reason));
    }
    n->accepted++;
    c->accepted++;
    h->seen_sensor[rec->record_type] = 1;
    h->last_source[rec->record_type] = rec->source_sequence;
    if (h->analysis_ok) {
        /* A record the analysis cannot place (no time, or out of order)
         * is counted there and shown in the advice line. */
        (void)plant_analysis_add(&h->analysis, rec);
    }
    line_start(h, "accepted");
    fprintf(h->log, " conn=%" PRIu64 " sensor=%s sequence=%" PRIu64
            " source_sequence=%" PRIu32 " valid=%d buffered=%zu", c->id,
            sensor_name(rec->record_type), rec->sequence,
            rec->source_sequence, (rec->flags & STORAGE_FLAG_VALID) != 0,
            h->writer.buffered_records);
    st = worse(st, line_end(h));
    return worse(st, after_write(h, "batch_full"));
}

/* hub_connection_data: see hub.h. */
hub_status hub_connection_data(hub *h, int slot, const uint8_t *data,
                               size_t len)
{
    hub_connection *c = &h->conns[slot];
    hub_status st = h->log_failed ? HUB_LOG_FAILED : HUB_OK;

    if (h->storage_failed) {
        return HUB_STORAGE_FAILED;
    }
    /* Every byte is used even after a text log failure, so no complete
     * message that was read is dropped unstored. */
    while (len > 0) {
        storage_record rec;
        size_t used = 0;
        uint8_t sensor_before = c->stream.record_type;
        wire_result w = wire_stream_next(&c->stream, data, len, &used, &rec);
        hub_status one;

        data += used;
        len -= used;
        if (w == WIRE_NEED_MORE) {
            break;
        }
        if (w != WIRE_OK) {
            hub_counts *n = counts_for(h, sensor_before);

            n->received++;
            n->rejected++;
            return worse(worse(st, HUB_CLOSE_CONNECTION),
                         log_rejected(h, c, sensor_before,
                                      wire_result_name(w)));
        }
        one = accept_record(h, slot, &rec);
        if (one == HUB_STORAGE_FAILED || one == HUB_CLOSE_CONNECTION) {
            return worse(st, one);
        }
        st = worse(st, one);
    }
    return st;
}

/* hub_connection_end: see hub.h. */
hub_status hub_connection_end(hub *h, int slot, hub_end_reason reason,
                              int os_errno)
{
    hub_connection *c = &h->conns[slot];
    size_t partial = wire_stream_partial_bytes(&c->stream);
    uint8_t sensor = c->stream.record_type;
    hub_status st;

    if (partial > 0) {
        counts_for(h, sensor)->partial++;
    }
    line_start(h, "conn_close");
    fprintf(h->log, " conn=%" PRIu64 " sensor=%s reason=%s errno=%d"
            " accepted=%" PRIu64, c->id, sensor_name(sensor),
            hub_end_reason_name(reason), os_errno, c->accepted);
    if (c->accepted > 0) {
        fprintf(h->log, " last_source_sequence=%" PRIu32,
                c->stream.last_source_sequence);
    } else {
        fputs(" last_source_sequence=none", h->log);
    }
    /* Only end-of-file proves the sender has nothing more queued. */
    fprintf(h->log, " partial_bytes=%zu unread=%s", partial,
            reason == HUB_END_EOF ? "none" : "unknown");
    st = line_end(h);
    memset(c, 0, sizeof *c);
    c->fd = -1;
    return st;
}

/* ---- timers ---- */

/* flush_due_ns: when the batch must be flushed (UINT64_MAX: never). */
static uint64_t flush_due_ns(const hub *h)
{
    if (h->storage_failed || !h->writer.is_open ||
        h->writer.buffered_records == 0) {
        return UINT64_MAX;
    }
    if (UINT64_MAX - h->writer.oldest_buffered_ns < HUB_FLUSH_AGE_NS) {
        return UINT64_MAX;
    }
    return h->writer.oldest_buffered_ns + HUB_FLUSH_AGE_NS;
}

/*
 * log_counts: the counters line, as event "heartbeat" (every
 * HUB_HEARTBEAT_PERIOD_NS) or "final_counts" (at hub_close).
 */
static hub_status log_counts(hub *h, const char *event, int important)
{
    char buf[FIELDS_CAP];

    (void)snprintf(buf, sizeof buf,
                   " connections=%zu next_sequence=%" PRIu64
                   " buffered=%zu stored_through=%" PRIu64
                   " light_received=%" PRIu64 " light_accepted=%" PRIu64
                   " light_rejected=%" PRIu64 " light_partial=%" PRIu64
                   " soil_received=%" PRIu64 " soil_accepted=%" PRIu64
                   " soil_rejected=%" PRIu64 " soil_partial=%" PRIu64
                   " unknown_received=%" PRIu64 " unknown_rejected=%" PRIu64
                   " unknown_partial=%" PRIu64,
                   hub_open_connections(h), h->writer.next_sequence,
                   h->writer.buffered_records, h->stored_through,
                   h->light.received, h->light.accepted, h->light.rejected,
                   h->light.partial, h->soil.received, h->soil.accepted,
                   h->soil.rejected, h->soil.partial, h->unknown.received,
                   h->unknown.rejected, h->unknown.partial);
    return emit(h, event, important, buf);
}

/* The analysis's own range limits must be the drivers' (wire v1). */
_Static_assert(PLANT_LIGHT_SATURATED_MLX == WIRE_LIGHT_MAX_VALID_MLX,
               "analysis and wire disagree on the largest light value");
_Static_assert(PLANT_SOIL_MAX_VALID_COUNTS ==
               SOIL_CAPACITANCE_MAX_VALID_COUNTS,
               "analysis and driver disagree on the largest soil value");

/* opt_wall: a sensor's last valid wall time, or "none" (also for 0). */
static const char *opt_wall(char *buf, size_t size,
                            const plant_sensor_track *tr)
{
    return opt_u64(buf, size,
                   tr->have_valid && tr->last_valid_wall_ns != 0,
                   tr->last_valid_wall_ns);
}

/* opt_untrusted: a sensor's last valid clock-untrusted flag, or "none". */
static const char *opt_untrusted(const plant_sensor_track *tr)
{
    if (!tr->have_valid) {
        return "none";
    }
    return tr->last_valid_clock_untrusted ? "1" : "0";
}

/* ignored: readings the analysis counted but could not use. */
static uint64_t ignored(const plant_sensor_track *tr)
{
    return tr->untimed + tr->out_of_order + tr->out_of_range;
}

/*
 * uncalibrated_list: the settings not calibrated yet, or "none". A dry
 * threshold counts as calibrated only when it is set AND measured: the
 * default 500 is a team choice, so it stays listed while it drives DRY.
 */
static const char *uncalibrated_list(const plant_analysis_result *r)
{
    int dry_ok = r->soil_dry_threshold_set && r->soil_dry_threshold_measured;

    if (!r->light_target_set && !dry_ok) {
        return "light_target,soil_dry_threshold";
    }
    if (!r->light_target_set) {
        return "light_target";
    }
    if (!dry_ok) {
        return "soil_dry_threshold";
    }
    return "none";
}

#define ADVICE_CAP 2048   /* the advice line's fields, notes included */

/*
 * log_advice: one advice line at the current time (docs/design.md,
 * "Analysis plan"). Values a sensor cannot give yet are "none", never 0.
 * The notes contain no '=' or '"' (plant_analysis.h).
 */
static hub_status log_advice(hub *h, const char *trigger)
{
    const plant_analysis_config *c = &h->analysis.cfg;
    plant_analysis_result r;
    char median[24];
    char trend[24];
    char low_days[24];
    char light_wall[24];
    char soil_wall[24];
    char moisture_pct[24];
    char buf[ADVICE_CAP];

    if (!h->analysis_ok) {
        return h->log_failed ? HUB_LOG_FAILED : HUB_OK;
    }
    if (h->now_errno != 0) {
        /* Without the time, every age would be wrong (a stale sensor
         * would look current): say so instead of advising. */
        (void)snprintf(buf, sizeof buf, " trigger=%s advice=none "
                       "reason=clock_unavailable", trigger);
        return emit(h, "advice", 0, buf);
    }
    if (plant_analysis_evaluate(&h->analysis, h->now_ns, &r) !=
        PLANT_ANALYSIS_OK) {
        return h->log_failed ? HUB_LOG_FAILED : HUB_OK;
    }
    if (r.trend_have) {
        (void)snprintf(trend, sizeof trend, "%" PRId64,
                       r.soil_trend_counts_per_hour);
    } else {
        (void)snprintf(trend, sizeof trend, "none");
    }
    /* One key=value advice line. EVALUATION.md and tools/eval/README.md
     * quote values from it by key (light_mlx_hours_24h), so keep key
     * names stable. The quoted notes contain spaces: soak/kv.h would
     * cut them at the first space, and no tool reads them. */
    (void)snprintf(
        buf, sizeof buf,
        " trigger=%s advice=%s uncalibrated=%s"
        " light_status=%s light=%s light_mlx_hours_24h=%" PRIu64
        " light_coverage_pct_24h=%" PRIu32
        " light_mlx_hours_this_hour=%" PRIu64
        " light_saturated_24h=%" PRIu32
        " light_days_judged=%" PRIu32 " light_low_days=%s"
        " light_last_wall_ns=%s light_clock_untrusted=%s"
        " light_ignored=%" PRIu64
        " soil_status=%s soil=%s soil_median_counts=%s"
        " soil_readings_used=%" PRIu32 " soil_trend=%s"
        " soil_trend_counts_per_hour=%s soil_last_wall_ns=%s"
        " soil_clock_untrusted=%s soil_ignored=%" PRIu64
        " soil_air_ref_counts=%" PRIu32 " soil_moist_ref_counts=%" PRIu32
        " soil_moisture_estimate_pct=%s soil_moisture_band=%s"
        " soil_moisture_refs=%s soil_estimate_dry_ref_counts=%" PRIu32
        " soil_estimate_wet_ref_counts=%" PRIu32
        " light_note=\"%s\" soil_note=\"%s\" soil_moisture_note=\"%s\""
        " trend_note=\"%s\"",
        trigger, plant_advice_name(r.advice), uncalibrated_list(&r),
        plant_sensor_status_name(r.light_status),
        plant_light_verdict_name(r.light), r.light_mlx_hours_24h,
        r.light_coverage_pct_24h, r.light_mlx_hours_this_hour,
        r.light_saturated_24h, r.light_days_judged,
        opt_u64(low_days, sizeof low_days, r.light_low_days_known,
                r.light_low_days),
        opt_wall(light_wall, sizeof light_wall, &h->analysis.light),
        opt_untrusted(&h->analysis.light), ignored(&h->analysis.light),
        plant_sensor_status_name(r.soil_status),
        plant_soil_state_name(r.soil),
        opt_u64(median, sizeof median, r.soil_have_median,
                r.soil_median_counts),
        r.soil_readings_used, plant_soil_trend_name(r.trend), trend,
        opt_wall(soil_wall, sizeof soil_wall, &h->analysis.soil),
        opt_untrusted(&h->analysis.soil), ignored(&h->analysis.soil),
        c->soil_air_ref_counts, c->soil_moist_ref_counts,
        opt_u64(moisture_pct, sizeof moisture_pct, r.soil_moisture_have,
                r.soil_moisture_estimate_pct),
        r.soil_moisture_have ? plant_moisture_band_name(r.soil_moisture_band)
                             : "none",
        r.soil_estimate_refs_measured ? "measured" : "provisional",
        c->soil_estimate_dry_ref_counts, c->soil_estimate_wet_ref_counts,
        plant_light_note(r.light),
        plant_soil_note(r.soil, r.soil_dry_threshold_set),
        plant_moisture_note(r.soil_moisture_band),
        plant_trend_note(r.trend));
    return emit(h, "advice", 0, buf);
}

/* hub_timers: see hub.h. */
hub_status hub_timers(hub *h)
{
    hub_status st = h->log_failed ? HUB_LOG_FAILED : HUB_OK;

    if (h->storage_failed) {
        return HUB_STORAGE_FAILED;
    }
    if (h->now_errno != 0) {
        return st;
    }
    if (h->now_ns >= flush_due_ns(h)) {
        storage_log_result r = storage_log_flush(&h->writer);

        if (r.status != STORAGE_LOG_OK) {
            return storage_failed(h, "flush_age", r, NULL);
        }
        st = worse(st, after_write(h, "age"));
    }
    if (h->now_ns >= h->next_heartbeat_ns) {
        st = worse(st, log_counts(h, "heartbeat", 0));
        h->next_heartbeat_ns += HUB_HEARTBEAT_PERIOD_NS;
        if (h->next_heartbeat_ns <= h->now_ns) {
            h->next_heartbeat_ns = h->now_ns + HUB_HEARTBEAT_PERIOD_NS;
        }
        /* Advice rides on the heartbeat, so hub_wait_ns is unchanged. */
        if (h->now_ns >= h->next_advice_ns) {
            st = worse(st, log_advice(h, "timer"));
            h->next_advice_ns += HUB_ADVICE_PERIOD_NS;
            if (h->next_advice_ns <= h->now_ns) {
                h->next_advice_ns = h->now_ns + HUB_ADVICE_PERIOD_NS;
            }
        }
    }
    return st;
}

/* hub_wait_ns: see hub.h. */
uint64_t hub_wait_ns(const hub *h)
{
    uint64_t next = h->next_heartbeat_ns;
    uint64_t flush = flush_due_ns(h);

    if (flush < next) {
        next = flush;
    }
    return next > h->now_ns ? next - h->now_ns : 0;
}

/* ---- close ---- */

/*
 * close_storage: flush and close the log, logging the saved range, or
 * the error and the unsaved range.
 */
static hub_status close_storage(hub *h)
{
    uint64_t buffered = h->writer.buffered_records;
    uint64_t first = h->writer.next_sequence - buffered;
    uint64_t last = h->writer.next_sequence - 1;
    char buf[FIELDS_CAP];
    storage_log_result r;
    hub_status st = h->log_failed ? HUB_LOG_FAILED : HUB_OK;

    if (h->storage_failed || !h->writer.is_open) {
        return HUB_STORAGE_FAILED;
    }
    r = storage_log_close(&h->writer);
    if (r.status == STORAGE_LOG_OS_ERROR &&
        r.stage == STORAGE_LOG_STAGE_CLOSE_FILE) {
        /* The flush and sync succeeded (the writer's batch is empty);
         * only close() failed, so nothing is unsaved. */
        if (buffered > 0) {
            (void)log_synced(h, first, last, "close");
        }
        return storage_failed(h, "close", r, NULL);
    }
    if (r.status != STORAGE_LOG_OK) {
        return storage_failed(h, "close", r, NULL);
    }
    if (buffered > 0) {
        st = worse(st, log_synced(h, first, last, "close"));
        (void)snprintf(buf, sizeof buf, " result=OK first_sequence=%" PRIu64
                       " last_sequence=%" PRIu64 " records=%" PRIu64
                       " stored_through=%" PRIu64, first, last, buffered,
                       h->stored_through);
    } else {
        (void)snprintf(buf, sizeof buf, " result=OK first_sequence=none "
                       "last_sequence=none records=0 stored_through=%" PRIu64,
                       h->stored_through);
    }
    return worse(st, emit(h, "store_close", 1, buf));
}

/* hub_close: see hub.h. */
hub_status hub_close(hub *h)
{
    hub_status st = close_storage(h);

    st = worse(st, log_counts(h, "final_counts", 1));
    return worse(st, log_advice(h, "close"));
}
