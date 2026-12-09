#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "hub/hub.h"
#include "ipc/wire.h"
#include "storage/log_writer.h"
#include "storage/record.h"
#include "../src/storage/log_writer_sys.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the hub core (hub/hub.h). Every message is SIMULATED test
 * data built by the test, and every time is a hand-picked fake monotonic
 * time: no sensor, socket or real clock is used, and no value is a
 * measurement. The shared log is a real file in a fresh mkdtemp
 * directory, read back with storage_record_decode. Storage failures come
 * from a syscall table that calls the real one but fails write,
 * fdatasync or close on request. The text log is a tmpfile, or
 * /dev/full for a failed text log write (Linux).
 */

#define SEC UINT64_C(1000000000)
#define T0 (UINT64_C(100) * SEC)
#define WALL_NS (UINT64_C(1700000000) * SEC)
#define PATH_CAP 512
#define TEXT_CAP 65536
#define MAX_RECORDS 128

static char temp_dir[PATH_CAP];
static char text[TEXT_CAP];

/* ---- a real syscall table that fails on request ---- */

static struct {
    int write_errno;      /* nonzero: every write fails */
    int fdatasync_errno;  /* nonzero: every fdatasync fails */
    int close_errno;      /* nonzero: closing the log file fails */
    int fsync_errno;      /* nonzero: every fsync (the directory) fails */
    int log_fd;           /* the log file's fd, once opened */
    unsigned writes;
    unsigned syncs;
} fault;

/* fault_open_append_at: the real call; remember the log's fd. */
static int fault_open_append_at(int dir_fd, const char *name)
{
    int fd = storage_log_real_sys.open_append_at(dir_fd, name);

    fault.log_fd = fd;
    return fd;
}

/* fault_write: fail with write_errno, else the real write. */
static ssize_t fault_write(int fd, const void *buf, size_t len)
{
    fault.writes++;
    if (fault.write_errno != 0) {
        errno = fault.write_errno;
        return -1;
    }
    return storage_log_real_sys.write(fd, buf, len);
}

/* fault_fdatasync: fail with fdatasync_errno, else the real call. */
static int fault_fdatasync(int fd)
{
    fault.syncs++;
    if (fault.fdatasync_errno != 0) {
        errno = fault.fdatasync_errno;
        return -1;
    }
    return storage_log_real_sys.fdatasync(fd);
}

/* fault_close: really close; then report close_errno for the log fd. */
static int fault_close(int fd)
{
    int rc = storage_log_real_sys.close(fd);

    if (rc == 0 && fd == fault.log_fd && fault.close_errno != 0) {
        errno = fault.close_errno;
        return -1;
    }
    return rc;
}

/* fault_fsync: fail with fsync_errno, else the real call. */
static int fault_fsync(int fd)
{
    if (fault.fsync_errno != 0) {
        errno = fault.fsync_errno;
        return -1;
    }
    return storage_log_real_sys.fsync(fd);
}

static storage_log_sys fault_sys;

/* fault_reset: no failures; the table calls the real syscalls. */
static void fault_reset(void)
{
    memset(&fault, 0, sizeof fault);
    fault.log_fd = -1;
    fault_sys = storage_log_real_sys;
    fault_sys.open_append_at = fault_open_append_at;
    fault_sys.write = fault_write;
    fault_sys.fdatasync = fault_fdatasync;
    fault_sys.close = fault_close;
    fault_sys.fsync = fault_fsync;
}

/* ---- files and text ---- */

/* make_temp_dir: a fresh, empty directory for one test. */
static void make_temp_dir(void)
{
    const char *base = getenv("TMPDIR");
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(temp_dir, sizeof temp_dir, "%s/hub-test.XXXXXX", base);
    assert(n > 0 && (size_t)n < sizeof temp_dir);
    assert(mkdtemp(temp_dir) != NULL);
}

/* remove_temp: delete the log file (if any) and the directory. */
static void remove_temp(void)
{
    char path[PATH_CAP];

    assert(snprintf(path, sizeof path, "%s/%s", temp_dir,
                    hub_log_file_name(1)) > 0);
    (void)unlink(path);
    assert(rmdir(temp_dir) == 0);
}

/* read_records: decode every record of the shared log; the count. */
static size_t read_records(storage_record *out, size_t cap)
{
    char path[PATH_CAP];
    uint8_t buf[STORAGE_RECORD_SIZE_BYTES];
    FILE *f;
    size_t n = 0;

    assert(snprintf(path, sizeof path, "%s/%s", temp_dir,
                    hub_log_file_name(1)) > 0);
    f = fopen(path, "rb");
    assert(f != NULL);
    while (fread(buf, 1, sizeof buf, f) == sizeof buf) {
        assert(n < cap);
        assert(storage_record_decode(buf, &out[n]) == STORAGE_RECORD_OK);
        n++;
    }
    assert(feof(f) && !ferror(f));
    assert(fclose(f) == 0);
    return n;
}

/* read_text: the whole text log so far, NUL-terminated, into text. */
static const char *read_text(FILE *log)
{
    size_t n;

    assert(fflush(log) == 0);
    rewind(log);
    n = fread(text, 1, sizeof text - 1, log);
    assert(!ferror(log));
    text[n] = '\0';
    assert(fseek(log, 0, SEEK_END) == 0);
    return text;
}

/* has: true if the text log contains s. */
static int has(FILE *log, const char *s)
{
    return strstr(read_text(log), s) != NULL;
}

/* every_line_simulated: every text line starts "SIMULATED proc=hub ". */
static void assert_every_line_simulated(FILE *log)
{
    const char *p = read_text(log);

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');

        assert(strncmp(p, "SIMULATED proc=hub event=", 25) == 0);
        assert(nl != NULL);
        p = nl + 1;
    }
}

/* ---- messages ---- */

/* message: a valid SIMULATED wire v1 message for type and source seq. */
static void message(uint8_t type, uint32_t source_sequence,
                    uint8_t out[WIRE_MESSAGE_SIZE_BYTES])
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.record_type = type;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.wall_clock_ns = WALL_NS + source_sequence;
    r.monotonic_ns = T0 + source_sequence;
    r.sensor_value = type == STORAGE_RECORD_TYPE_LIGHT ? 10000 : 500;
    r.source_sequence = source_sequence;
    assert(storage_record_encode(&r, out) == STORAGE_RECORD_OK);
}

/* send: one message on slot; the hub's status. */
static hub_status send(hub *h, int slot, uint8_t type, uint32_t seq)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];

    message(type, seq, buf);
    return hub_connection_data(h, slot, buf, sizeof buf);
}

/* open_hub: a SIMULATED hub at T0 on temp_dir, with the fault table. */
static FILE *open_hub(hub *h)
{
    hub_start start;
    FILE *log = tmpfile();

    assert(log != NULL);
    memset(&start, 0, sizeof start);
    start.wall_ns = (int64_t)WALL_NS;
    start.mono_ns = (int64_t)T0;
    start.trust = CAPTURE_CLOCK_TRUSTED;
    fault_reset();
    make_temp_dir();
    assert(hub_open(h, log, temp_dir, 1, &start, &fault_sys) == HUB_OK);
    return log;
}

/* connect: a new connection on a made-up fd; its slot. */
static int connect_slot(hub *h, int fd)
{
    int slot = -2;

    assert(hub_connection_open(h, fd, &slot) == HUB_OK);
    assert(slot >= 0);
    return slot;
}

/* reopen_hub: a SIMULATED hub at T0 + 1 s on the existing temp_dir (a
 * restart), with a fresh text log; the hub's status. */
static hub_status reopen_hub(hub *h, FILE **log)
{
    hub_start start;

    *log = tmpfile();
    assert(*log != NULL);
    memset(&start, 0, sizeof start);
    start.wall_ns = (int64_t)(WALL_NS + SEC);
    start.mono_ns = (int64_t)(T0 + SEC);
    start.trust = CAPTURE_CLOCK_TRUSTED;
    fault_reset();
    return hub_open(h, *log, temp_dir, 1, &start, &fault_sys);
}

/* log_bytes: all of the SIMULATED shared log into buf; its length. */
static size_t log_bytes(uint8_t *buf, size_t cap)
{
    char path[PATH_CAP];
    FILE *f;
    size_t n;

    assert(snprintf(path, sizeof path, "%s/%s", temp_dir,
                    hub_log_file_name(1)) > 0);
    f = fopen(path, "rb");
    assert(f != NULL);
    n = fread(buf, 1, cap, f);
    assert(!ferror(f) && fgetc(f) == EOF);
    assert(fclose(f) == 0);
    return n;
}

/* append_log: add len bytes of buf to the end of the shared log, as a
 * crash in the middle of a write or a damaged disk could. */
static void append_log(const uint8_t *buf, size_t len)
{
    char path[PATH_CAP];
    FILE *f;

    assert(snprintf(path, sizeof path, "%s/%s", temp_dir,
                    hub_log_file_name(1)) > 0);
    f = fopen(path, "ab");
    assert(f != NULL);
    assert(fwrite(buf, 1, len, f) == len);
    assert(fclose(f) == 0);
}

/* first_run: open a hub, store light readings 1..3 (sequences 2..4
 * after START), and stop it cleanly; the text log is closed. */
static void first_run(void)
{
    static hub h;
    FILE *log = open_hub(&h);
    int light = connect_slot(&h, 10);
    uint32_t i;

    for (i = 1; i <= 3; i++) {
        assert(send(&h, light, STORAGE_RECORD_TYPE_LIGHT, i) == HUB_OK);
    }
    assert(hub_connection_end(&h, light, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
}

/* ---- tests ---- */

/*
 * test_open_start: open writes and syncs a START record at sequence 1,
 * logs it as saved, and logs the first heartbeat at startup.
 */
static void test_open_start(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    FILE *log = open_hub(&h);

    assert(h.writer.next_sequence == 2 && h.writer.buffered_records == 0);
    assert(h.stored_through == 1);
    assert(read_records(recs, MAX_RECORDS) == 1);
    assert(recs[0].record_type == STORAGE_RECORD_TYPE_START);
    assert(recs[0].sequence == 1);
    assert(recs[0].flags == STORAGE_FLAG_SIMULATED);
    assert(recs[0].monotonic_ns == T0 && recs[0].wall_clock_ns == WALL_NS);
    assert(has(log, "event=store_sync mono_ns=100000000000 first_sequence=1 "
                    "last_sequence=1 records=1 reason=start"));
    assert(has(log, "event=heartbeat mono_ns=100000000000 "));
    assert(hub_close(&h) == HUB_OK);
    assert_every_line_simulated(log);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_two_sensors_shared_numbering: light and soil readings from two
 * connections, one sent byte by byte, are numbered in the order the hub
 * accepted them and stored in one log.
 */
static void test_two_sensors_shared_numbering(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int light = connect_slot(&h, 10);
    int soil = connect_slot(&h, 11);
    size_t i;

    assert(send(&h, light, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(send(&h, soil, STORAGE_RECORD_TYPE_SOIL, 1) == HUB_OK);
    message(STORAGE_RECORD_TYPE_LIGHT, 2, buf);
    for (i = 0; i < sizeof buf; i++) {
        assert(hub_connection_data(&h, light, buf + i, 1) == HUB_OK);
    }
    assert(send(&h, soil, STORAGE_RECORD_TYPE_SOIL, 2) == HUB_OK);
    assert(h.light.accepted == 2 && h.soil.accepted == 2);
    assert(h.light.received == 2 && h.soil.received == 2);
    assert(has(log, "event=conn_sensor mono_ns=100000000000 conn=1 "
                    "sensor=light first_source_sequence=1"));
    assert(has(log, "event=accepted mono_ns=100000000000 conn=2 "
                    "sensor=soil sequence=3 source_sequence=1 valid=1"));

    assert(hub_connection_end(&h, light, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_connection_end(&h, soil, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(has(log, "event=store_close mono_ns=100000000000 result=OK "
                    "first_sequence=2 last_sequence=5 records=4 "
                    "stored_through=5"));
    assert(has(log, "event=final_counts mono_ns=100000000000 connections=0 "
                    "next_sequence=6 buffered=0 stored_through=5 "
                    "light_received=2 light_accepted=2 "));

    assert(read_records(recs, MAX_RECORDS) == 5);
    assert(recs[1].sequence == 2 && recs[1].source_sequence == 1 &&
           recs[1].record_type == STORAGE_RECORD_TYPE_LIGHT);
    assert(recs[2].sequence == 3 && recs[2].source_sequence == 1 &&
           recs[2].record_type == STORAGE_RECORD_TYPE_SOIL);
    assert(recs[3].sequence == 4 && recs[3].source_sequence == 2 &&
           recs[3].record_type == STORAGE_RECORD_TYPE_LIGHT);
    assert(recs[4].sequence == 5 && recs[4].source_sequence == 2 &&
           recs[4].record_type == STORAGE_RECORD_TYPE_SOIL);
    /* The capture timestamps are kept as sent, never replaced. */
    assert(recs[4].monotonic_ns == T0 + 2);
    assert_every_line_simulated(log);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_bad_sender: a corrupt message closes only that connection; the
 * other sensor keeps working, and nothing from the bad message is stored.
 */
static void test_bad_sender(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int light = connect_slot(&h, 10);
    int soil = connect_slot(&h, 11);

    message(STORAGE_RECORD_TYPE_LIGHT, 1, buf);
    buf[33] ^= 0x01;   /* the value; the CRC no longer matches */
    assert(hub_connection_data(&h, light, buf, sizeof buf) ==
           HUB_CLOSE_CONNECTION);
    assert(has(log, "event=rejected mono_ns=100000000000 conn=1 "
                    "sensor=unknown reason=BAD_CRC"));
    assert(h.unknown.received == 1 && h.unknown.rejected == 1);
    assert(hub_connection_end(&h, light, HUB_END_REJECTED, 0) == HUB_OK);
    assert(has(log, "event=conn_close mono_ns=100000000000 conn=1 "
                    "sensor=unknown reason=REJECTED"));
    assert(has(log, " unread=unknown"));

    assert(send(&h, soil, STORAGE_RECORD_TYPE_SOIL, 1) == HUB_OK);
    assert(hub_connection_end(&h, soil, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(read_records(recs, MAX_RECORDS) == 2);
    assert(recs[1].record_type == STORAGE_RECORD_TYPE_SOIL &&
           recs[1].sequence == 2);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_connection_rules: a second sender for a sensor is rejected
 * (SENSOR_IN_USE); after the first closes, a new connection may take the
 * sensor. A LIVE message to a SIMULATED hub, a falling source sequence
 * and a sensor change are rejected too.
 */
static void test_connection_rules(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    storage_record r;
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    int b = connect_slot(&h, 11);
    int c;

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 5) == HUB_OK);
    assert(send(&h, b, STORAGE_RECORD_TYPE_LIGHT, 1) ==
           HUB_CLOSE_CONNECTION);
    assert(has(log, "conn=2 sensor=light reason=SENSOR_IN_USE"));
    assert(hub_connection_end(&h, b, HUB_END_REJECTED, 0) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 4) ==
           HUB_CLOSE_CONNECTION);
    assert(has(log, "conn=1 sensor=light reason=SEQUENCE_NOT_INCREASING"));
    assert(hub_connection_end(&h, a, HUB_END_REJECTED, 0) == HUB_OK);

    /* A restarted capture starts at 1 again on a new connection. */
    c = connect_slot(&h, 12);
    assert(send(&h, c, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(send(&h, c, STORAGE_RECORD_TYPE_SOIL, 2) == HUB_CLOSE_CONNECTION);
    assert(has(log, "conn=3 sensor=light reason=WRONG_SENSOR"));
    assert(hub_connection_end(&h, c, HUB_END_REJECTED, 0) == HUB_OK);

    c = connect_slot(&h, 13);
    message(STORAGE_RECORD_TYPE_SOIL, 1, buf);
    assert(storage_record_decode(buf, &r) == STORAGE_RECORD_OK);
    r.flags &= (uint16_t)~STORAGE_FLAG_SIMULATED;
    assert(storage_record_encode(&r, buf) == STORAGE_RECORD_OK);
    assert(hub_connection_data(&h, c, buf, sizeof buf) ==
           HUB_CLOSE_CONNECTION);
    assert(has(log, "conn=4 sensor=unknown reason=SIMULATED_MISMATCH"));
    assert(hub_connection_end(&h, c, HUB_END_REJECTED, 0) == HUB_OK);

    assert(h.light.accepted == 2 && h.light.rejected == 3);
    assert(h.unknown.rejected == 1 && h.soil.received == 0);
    assert(hub_close(&h) == HUB_OK);
    assert(read_records(recs, MAX_RECORDS) == 3);
    assert(recs[1].source_sequence == 5 && recs[2].source_sequence == 1);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_partial_and_unknown: bytes of an incomplete message at close are
 * counted and logged; a connection closed other than by end-of-file says
 * its later readings are unknown, with the last source sequence.
 */
static void test_partial_and_unknown(void)
{
    static hub h;
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    int b = connect_slot(&h, 11);

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 7) == HUB_OK);
    message(STORAGE_RECORD_TYPE_LIGHT, 8, buf);
    assert(hub_connection_data(&h, a, buf, 20) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(h.light.partial == 1 && h.light.accepted == 1);
    assert(has(log, "event=conn_close mono_ns=100000000000 conn=1 "
                    "sensor=light reason=EOF errno=0 accepted=1 "
                    "last_source_sequence=7 partial_bytes=20 unread=none"));

    assert(send(&h, b, STORAGE_RECORD_TYPE_SOIL, 3) == HUB_OK);
    assert(hub_connection_end(&h, b, HUB_END_DRAIN_LIMIT, 0) == HUB_OK);
    assert(has(log, "conn=2 sensor=soil reason=DRAIN_LIMIT errno=0 "
                    "accepted=1 last_source_sequence=3 partial_bytes=0 "
                    "unread=unknown"));

    b = connect_slot(&h, 12);   /* no message at all */
    assert(hub_connection_end(&h, b, HUB_END_READ_ERROR, ECONNRESET) ==
           HUB_OK);
    assert(has(log, "conn=3 sensor=unknown reason=READ_ERROR errno="));
    assert(has(log, "last_source_sequence=none partial_bytes=0 "
                    "unread=unknown"));
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/* test_connection_limit: the ninth connection gets no slot. */
static void test_connection_limit(void)
{
    static hub h;
    FILE *log = open_hub(&h);
    int slots[HUB_MAX_CONNECTIONS];
    int slot = -2;
    int i;

    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        slots[i] = connect_slot(&h, 10 + i);
    }
    assert(hub_open_connections(&h) == HUB_MAX_CONNECTIONS);
    assert(hub_connection_open(&h, 99, &slot) == HUB_OK);
    assert(slot == -1);
    assert(has(log, "event=conn_refused mono_ns=100000000000 reason=limit "
                    "open=8 limit=8 unread=unknown"));
    assert(hub_connection_end(&h, slots[3], HUB_END_EOF, 0) == HUB_OK);
    assert(hub_connection_open(&h, 99, &slot) == HUB_OK);
    assert(slot == slots[3]);
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        assert(hub_connection_end(&h, slots[i], HUB_END_SHUTDOWN, 0) ==
               HUB_OK);
    }
    assert(hub_open_connections(&h) == 0);
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_flush_without_readings: with no further readings, the batch is
 * flushed when its oldest record is 59 s old (not before), and the
 * saved range is logged. hub_wait_ns points at the next heartbeat or
 * flush, whichever is first.
 */
static void test_flush_without_readings(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    uint64_t t;

    assert(hub_wait_ns(&h) == HUB_HEARTBEAT_PERIOD_NS);
    hub_set_time(&h, T0 + 1 * SEC, 0);
    assert(send(&h, a, STORAGE_RECORD_TYPE_SOIL, 1) == HUB_OK);
    assert(h.writer.buffered_records == 1);

    for (t = T0 + 10 * SEC; t < T0 + 60 * SEC; t += 10 * SEC) {
        hub_set_time(&h, t, 0);
        assert(hub_timers(&h) == HUB_OK);
        assert(h.writer.buffered_records == 1);
    }
    hub_set_time(&h, T0 + 60 * SEC - 1, 0);   /* 58.999... s old */
    assert(hub_timers(&h) == HUB_OK);
    assert(h.writer.buffered_records == 1);
    assert(hub_wait_ns(&h) == 1);             /* the flush is next */
    hub_set_time(&h, T0 + 60 * SEC, 0);       /* exactly 59 s old */
    assert(hub_timers(&h) == HUB_OK);
    assert(h.writer.buffered_records == 0 && h.stored_through == 2);
    assert(has(log, "event=store_sync mono_ns=160000000000 "
                    "first_sequence=2 last_sequence=2 records=1 "
                    "reason=age"));
    assert(read_records(recs, MAX_RECORDS) == 2);   /* on disk now */

    /* Heartbeats were logged every 10 s without readings. */
    assert(has(log, "event=heartbeat mono_ns=150000000000 connections=1 "));
    assert(hub_wait_ns(&h) == HUB_HEARTBEAT_PERIOD_NS);

    /* A failed clock read makes nothing due and logs no time. */
    hub_set_time(&h, 0, EINVAL);
    assert(hub_timers(&h) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(has(log, "event=conn_close mono_ns=none conn=1 "));
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/* test_batch_full: the 32nd buffered record writes the batch at once. */
static void test_batch_full(void)
{
    static hub h;
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    uint32_t seq;

    for (seq = 1; seq < STORAGE_LOG_BATCH_RECORDS; seq++) {
        assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, seq) == HUB_OK);
    }
    assert(h.writer.buffered_records == STORAGE_LOG_BATCH_RECORDS - 1);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, seq) == HUB_OK);
    assert(h.writer.buffered_records == 0 && h.stored_through == 33);
    assert(has(log, "first_sequence=2 last_sequence=33 records=32 "
                    "reason=batch_full"));
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(has(log, "event=store_close mono_ns=100000000000 result=OK "
                    "first_sequence=none last_sequence=none records=0 "
                    "stored_through=33"));
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_write_failure_on_age_flush: a failed write is fatal and logs the
 * exact unsaved range; the hub then refuses more data without crashing,
 * and close reports the earlier failure without closing twice.
 */
static void test_write_failure_on_age_flush(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 2) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 3) == HUB_OK);
    fault.write_errno = EIO;
    hub_set_time(&h, T0 + HUB_FLUSH_AGE_NS, 0);
    assert(hub_timers(&h) == HUB_STORAGE_FAILED);
    assert(h.storage_failed && !h.writer.is_open);
    read_text(log);
    assert(strstr(text, "event=store_error mono_ns=159000000000 op=flush_age "
                        "result=OS_ERROR stage=WRITE errno=5 ") != NULL);
    assert(strstr(text, " stored_through=1 unsaved_first=2 unsaved_last=4 "
                        "unsaved_records=3") != NULL);

    /* Later calls are refused as storage failure, not stored. */
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 4) == HUB_STORAGE_FAILED);
    assert(hub_timers(&h) == HUB_STORAGE_FAILED);
    assert(hub_connection_end(&h, a, HUB_END_HUB_FAILED, 0) == HUB_OK);
    assert(has(log, "reason=HUB_FAILED errno=0 accepted=3 "
                    "last_source_sequence=3 partial_bytes=0 "
                    "unread=unknown"));
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    assert(read_records(recs, MAX_RECORDS) == 1);   /* START only */
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_sync_failure_on_full_batch: the append that fills the batch
 * triggers a failed fdatasync; the unsaved range includes that newest
 * record, even though its bytes may have reached the file.
 */
static void test_sync_failure_on_full_batch(void)
{
    static hub h;
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    uint32_t seq;

    for (seq = 1; seq < STORAGE_LOG_BATCH_RECORDS; seq++) {
        assert(send(&h, a, STORAGE_RECORD_TYPE_SOIL, seq) == HUB_OK);
    }
    fault.fdatasync_errno = EIO;
    assert(send(&h, a, STORAGE_RECORD_TYPE_SOIL, seq) == HUB_STORAGE_FAILED);
    read_text(log);
    assert(strstr(text, "event=store_error mono_ns=100000000000 op=append "
                        "result=OS_ERROR stage=SYNC errno=5 ") != NULL);
    assert(strstr(text, " stored_through=1 unsaved_first=2 unsaved_last=33 "
                        "unsaved_records=32 record_sequence=33 "
                        "record_sensor=soil record_source_sequence=32")
           != NULL);
    /* The 32nd record was counted as received but not as accepted. */
    assert(h.soil.received == 32 && h.soil.accepted == 31);
    assert(hub_connection_end(&h, a, HUB_END_HUB_FAILED, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_close_failures: a failed final flush logs the unsaved range; a
 * failed close() after a good sync is an error, but nothing is unsaved.
 */
static void test_close_failures(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 2) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    fault.fdatasync_errno = EIO;
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    read_text(log);
    assert(strstr(text, "event=store_error mono_ns=100000000000 op=close "
                        "result=OS_ERROR stage=SYNC errno=5 ") != NULL);
    assert(strstr(text, " stored_through=1 unsaved_first=2 unsaved_last=3 "
                        "unsaved_records=2") != NULL);
    assert(!h.writer.is_open);
    assert(fclose(log) == 0);
    remove_temp();

    log = open_hub(&h);
    a = connect_slot(&h, 10);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    fault.close_errno = EIO;
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    read_text(log);
    assert(strstr(text, "event=store_sync mono_ns=100000000000 "
                        "first_sequence=2 last_sequence=2 records=1 "
                        "reason=close") != NULL);
    assert(strstr(text, "op=close result=OS_ERROR stage=CLOSE_FILE errno=5 ")
           != NULL);
    assert(strstr(text, " stored_through=2 unsaved=none") != NULL);
    assert(read_records(recs, MAX_RECORDS) == 2);
    assert(fclose(log) == 0);
    remove_temp();
}

/* test_open_failure: a storage failure while opening (here, a missing
 * folder) is logged as store_error and fails the open. */
static void test_open_failure(void)
{
    static hub h;
    hub_start start;
    char missing[PATH_CAP];
    FILE *log = tmpfile();

    assert(log != NULL);
    make_temp_dir();
    assert(snprintf(missing, sizeof missing, "%s/no-such-dir", temp_dir) >
           0);
    memset(&start, 0, sizeof start);
    start.mono_ns = (int64_t)T0;
    start.wall_ns = (int64_t)WALL_NS;
    assert(hub_open(&h, log, missing, 1, &start, NULL) ==
           HUB_STORAGE_FAILED);
    assert(has(log, "event=store_error mono_ns=100000000000 op=recover "
                    "result=OS_ERROR stage=OPEN_DIR errno=2 "));
    assert(!h.writer.is_open);
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_writer_open_failure: recovery succeeds, but the writer's own open
 * then fails (here, syncing the folder); it is logged as op=open, and no
 * store_open line or START follows.
 */
static void test_writer_open_failure(void)
{
    static hub h;
    hub_start start;
    FILE *log = tmpfile();

    assert(log != NULL);
    make_temp_dir();
    memset(&start, 0, sizeof start);
    start.mono_ns = (int64_t)T0;
    start.wall_ns = (int64_t)WALL_NS;
    fault_reset();
    fault.fsync_errno = EIO;
    assert(hub_open(&h, log, temp_dir, 1, &start, &fault_sys) ==
           HUB_STORAGE_FAILED);
    assert(has(log, " result=OK stage=NONE errno=0 size_bytes=0 "));
    assert(has(log, "event=store_error mono_ns=100000000000 op=open "
                    "result=OS_ERROR stage=SYNC_DIR errno=5 "));
    assert(!has(log, "event=store_open"));
    assert(fault.writes == 0);
    assert(!h.writer.is_open);
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_restart_continues: a hub restarted on the same folder recovers
 * the log, keeps every record, writes START at the next sequence and
 * numbers new readings after it.
 */
static void test_restart_continues(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    FILE *log;
    int light;

    first_run();   /* makes temp_dir */
    assert(reopen_hub(&h, &log) == HUB_OK);
    assert(has(log, "event=store_recovery mono_ns=101000000000 "
                    "file=SIMULATED-plant-0000000000000001.log result=OK "
                    "stage=NONE errno=0 size_bytes=192 valid_records=4 "
                    "skipped_records=0 first_skipped_offset=none "
                    "damaged_end_offset=none removed_bytes=0 "
                    "last_valid_sequence=4 next_sequence=5"));
    assert(has(log, "event=store_open mono_ns=101000000000 dir="));
    assert(has(log, " first_sequence=5\n"));
    assert(has(log, "event=store_sync mono_ns=101000000000 first_sequence=5 "
                    "last_sequence=5 records=1 reason=start"));
    assert(h.stored_through == 5 && h.writer.next_sequence == 6);

    /* The new run's capture starts again at source sequence 1. */
    light = connect_slot(&h, 10);
    assert(send(&h, light, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(has(log, "sensor=light sequence=6 source_sequence=1 valid=1"));
    assert(hub_connection_end(&h, light, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);

    assert(read_records(recs, MAX_RECORDS) == 6);
    assert(recs[0].record_type == STORAGE_RECORD_TYPE_START);
    assert(recs[3].sequence == 4 && recs[3].source_sequence == 3);
    assert(recs[4].record_type == STORAGE_RECORD_TYPE_START &&
           recs[4].sequence == 5 && recs[4].monotonic_ns == T0 + SEC &&
           recs[4].wall_clock_ns == WALL_NS + SEC);
    assert(recs[5].sequence == 6 && recs[5].source_sequence == 1);
    assert_every_line_simulated(log);
    assert(fclose(log) == 0);
    remove_temp();
}

/* later_clock: a fake monotonic clock that reads T0 + 8 s, as if
 * recovery took 7 s after a start read at T0 + 1 s. */
static int later_clock(void *ctx, uint64_t *ns)
{
    (void)ctx;
    *ns = T0 + 8 * SEC;
    return 0;
}

/*
 * test_restart_time_after_recovery: with a clock in hub_start, the lines
 * from recovery on (store_recovery, store_open, the START sync and the
 * first heartbeat) carry the time after recovery, not the start time;
 * the START record keeps the clocks read at startup.
 */
static void test_restart_time_after_recovery(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    hub_start start;
    FILE *log = tmpfile();

    first_run();   /* makes temp_dir */
    assert(log != NULL);
    memset(&start, 0, sizeof start);
    start.wall_ns = (int64_t)(WALL_NS + SEC);
    start.mono_ns = (int64_t)(T0 + SEC);
    start.read_clock = later_clock;
    fault_reset();
    assert(hub_open(&h, log, temp_dir, 1, &start, &fault_sys) == HUB_OK);
    assert(has(log, "event=store_recovery mono_ns=108000000000 "));
    assert(has(log, "event=store_open mono_ns=108000000000 "));
    assert(has(log, "event=store_sync mono_ns=108000000000 first_sequence=5 "));
    assert(has(log, "event=heartbeat mono_ns=108000000000 "));
    assert(!has(log, "mono_ns=101000000000"));
    assert(hub_close(&h) == HUB_OK);
    assert(read_records(recs, MAX_RECORDS) == 5);
    assert(recs[4].monotonic_ns == T0 + SEC);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_restart_after_torn_write: a damaged end (a damaged record and
 * part of another) is cut, logged with its offset, and numbering
 * continues after the last valid record.
 */
static void test_restart_after_torn_write(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    uint8_t junk[STORAGE_RECORD_SIZE_BYTES + 20];
    FILE *log;

    first_run();   /* makes temp_dir */
    memset(junk, 0, sizeof junk);
    append_log(junk, sizeof junk);
    assert(reopen_hub(&h, &log) == HUB_OK);
    assert(has(log, " result=OK stage=NONE errno=0 size_bytes=260 "
                    "valid_records=4 skipped_records=0 "
                    "first_skipped_offset=none damaged_end_offset=192 "
                    "removed_bytes=68 last_valid_sequence=4 "
                    "next_sequence=5"));
    assert(hub_close(&h) == HUB_OK);
    assert(read_records(recs, MAX_RECORDS) == 5);
    assert(recs[4].record_type == STORAGE_RECORD_TYPE_START &&
           recs[4].sequence == 5);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_restart_refused: a record that decodes but is out of place cannot
 * come from a torn write: recovery refuses, the hub fails to open, and
 * the file is left byte for byte as it was.
 */
static void test_restart_refused(void)
{
    static hub h;
    uint8_t before[MAX_RECORDS * STORAGE_RECORD_SIZE_BYTES];
    uint8_t after[MAX_RECORDS * STORAGE_RECORD_SIZE_BYTES];
    uint8_t extra[STORAGE_RECORD_SIZE_BYTES];
    storage_record r;
    size_t len;
    FILE *log;

    first_run();   /* makes temp_dir */
    memset(&r, 0, sizeof r);
    r.record_type = STORAGE_RECORD_TYPE_LIGHT;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.sequence = 9;   /* the next would be 5 */
    assert(storage_record_encode(&r, extra) == STORAGE_RECORD_OK);
    append_log(extra, sizeof extra);
    len = log_bytes(before, sizeof before);

    assert(reopen_hub(&h, &log) == HUB_STORAGE_FAILED);
    assert(has(log, " result=OUT_OF_PLACE stage=NONE errno=0 size_bytes=240 "
                    "valid_records=4 "));
    /* A refusal found no damaged end: the record at 192 is whole. */
    assert(has(log, " damaged_end_offset=none removed_bytes=0 "));
    assert(has(log, " next_sequence=none refused_offset=192"));
    assert(has(log, "event=store_error mono_ns=101000000000 op=recover "
                    "result=OUT_OF_PLACE "));
    assert(!has(log, "event=store_open"));
    assert(!h.writer.is_open);
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    assert(log_bytes(after, sizeof after) == len);
    assert(memcmp(after, before, len) == 0);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_text_log_failure: a text log that cannot be written is fatal, but
 * the reading was still appended, and hub_close still saves it.
 */
static void test_text_log_failure(void)
{
    static hub h;
    storage_record recs[MAX_RECORDS];
    hub_start start;
    uint8_t two[2 * WIRE_MESSAGE_SIZE_BYTES];
    FILE *err_out;
    FILE *full = fopen("/dev/full", "w");
    int a;
    int slot = -2;

    assert(full != NULL);
    assert(setvbuf(full, NULL, _IONBF, 0) == 0);
    memset(&start, 0, sizeof start);
    start.mono_ns = (int64_t)T0;
    start.wall_ns = (int64_t)WALL_NS;
    fault_reset();
    make_temp_dir();
    /* START is stored before the failed lines are noticed. */
    assert(hub_open(&h, full, temp_dir, 1, &start, &fault_sys) ==
           HUB_LOG_FAILED);
    assert(h.writer.is_open && h.log_failed);
    h.err = err_out = tmpfile();
    assert(err_out != NULL);
    assert(hub_connection_open(&h, 10, &slot) == HUB_LOG_FAILED);
    a = slot;
    assert(a >= 0);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_LOG_FAILED);
    assert(h.light.accepted == 1);
    /* Two messages read together are both stored, not only the first. */
    message(STORAGE_RECORD_TYPE_LIGHT, 2, two);
    message(STORAGE_RECORD_TYPE_LIGHT, 3, two + WIRE_MESSAGE_SIZE_BYTES);
    assert(hub_connection_data(&h, a, two, sizeof two) == HUB_LOG_FAILED);
    assert(h.light.accepted == 3);
    assert(hub_connection_end(&h, a, HUB_END_HUB_FAILED, 0) ==
           HUB_LOG_FAILED);
    assert(hub_close(&h) == HUB_LOG_FAILED);
    assert(read_records(recs, MAX_RECORDS) == 4);
    assert(recs[1].source_sequence == 1 && recs[1].sequence == 2);
    assert(recs[3].source_sequence == 3 && recs[3].sequence == 4);
    /* The saved range still reaches stderr. */
    assert(strstr(read_text(err_out), "event=store_sync mono_ns=100000000000 "
                  "first_sequence=2 last_sequence=4 records=3 reason=close")
           != NULL);
    assert(strstr(text, "event=final_counts ") != NULL);
    assert(fclose(err_out) == 0);
    assert(fclose(full) == 0 || errno == ENOSPC);
    remove_temp();
}

/*
 * test_storage_loss_after_log_failure: the text log has failed, then the
 * final flush fails too: the unsaved range is reported on stderr (h.err),
 * so the loss is not left unreported.
 */
static void test_storage_loss_after_log_failure(void)
{
    static hub h;
    hub_start start;
    FILE *full = fopen("/dev/full", "w");
    FILE *err_out = tmpfile();
    int slot = -2;

    assert(full != NULL && err_out != NULL);
    assert(setvbuf(full, NULL, _IONBF, 0) == 0);
    memset(&start, 0, sizeof start);
    start.mono_ns = (int64_t)T0;
    start.wall_ns = (int64_t)WALL_NS;
    fault_reset();
    make_temp_dir();
    assert(hub_open(&h, full, temp_dir, 1, &start, &fault_sys) ==
           HUB_LOG_FAILED);
    h.err = err_out;
    assert(hub_connection_open(&h, 10, &slot) == HUB_LOG_FAILED);
    assert(send(&h, slot, STORAGE_RECORD_TYPE_SOIL, 1) == HUB_LOG_FAILED);
    assert(send(&h, slot, STORAGE_RECORD_TYPE_SOIL, 2) == HUB_LOG_FAILED);
    assert(hub_connection_end(&h, slot, HUB_END_HUB_FAILED, 0) ==
           HUB_LOG_FAILED);
    fault.fdatasync_errno = EIO;
    assert(hub_close(&h) == HUB_STORAGE_FAILED);
    read_text(err_out);
    assert(strstr(text, "SIMULATED proc=hub event=store_error "
                        "mono_ns=100000000000 op=close result=OS_ERROR "
                        "stage=SYNC errno=5 ") != NULL);
    assert(strstr(text, " stored_through=1 unsaved_first=2 unsaved_last=3 "
                        "unsaved_records=2") != NULL);
    assert(strstr(text, "event=final_counts ") != NULL);
    assert(fclose(err_out) == 0);
    assert(fclose(full) == 0 || errno == ENOSPC);
    remove_temp();
}

/* fake_clock: hands out *(uint64_t *)ctx, or fails when it is 0. */
static int fake_clock(void *ctx, uint64_t *ns)
{
    uint64_t t = *(const uint64_t *)ctx;

    if (t == 0) {
        return EINVAL;
    }
    *ns = t;
    return 0;
}

/*
 * test_sync_time: store_sync carries the time read right after the
 * sync, not the time read before it (sample-to-storage latency).
 */
static void test_sync_time(void)
{
    static hub h;
    uint64_t after_sync = T0 + 61 * SEC;
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);

    hub_set_clock(&h, fake_clock, &after_sync);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    hub_set_time(&h, T0 + HUB_FLUSH_AGE_NS, 0);
    assert(hub_timers(&h) == HUB_OK);
    assert(has(log, "event=store_sync mono_ns=161000000000 "
                    "first_sequence=2 last_sequence=2 records=1 reason=age"));
    after_sync = 0;   /* a failed read after the sync is shown as such */
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 2) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(has(log, "event=store_sync mono_ns=none first_sequence=3 "
                    "last_sequence=3 records=1 reason=close mono_errno=22"));
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_possible_gap: a new connection whose first source sequence does
 * not follow the sensor's last accepted one is a possible gap; one that
 * follows is not. The first connection only sets the starting point.
 */
static void test_possible_gap(void)
{
    static hub h;
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 4) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 5) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(!has(log, "event=possible_gap"));

    a = connect_slot(&h, 11);   /* a reconnect that loses nothing */
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 6) == HUB_OK);
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(!has(log, "event=possible_gap"));

    a = connect_slot(&h, 12);   /* 7 and 8 never arrived */
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 9) == HUB_OK);
    assert(has(log, "event=possible_gap mono_ns=100000000000 sensor=light "
                    "conn=3 previous_last_source_sequence=6 "
                    "first_source_sequence=9"));
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);

    a = connect_slot(&h, 13);   /* a capture restart starts at 1 again */
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(has(log, "previous_last_source_sequence=9 "
                    "first_source_sequence=1"));
    /* Soil has its own starting point. */
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    a = connect_slot(&h, 14);
    assert(send(&h, a, STORAGE_RECORD_TYPE_SOIL, 30) == HUB_OK);
    assert(!has(log, "sensor=soil conn=5 previous"));
    assert(hub_connection_end(&h, a, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/* test_heartbeat_counts: the heartbeat line carries the counters. */
static void test_heartbeat_counts(void)
{
    static hub h;
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int a = connect_slot(&h, 10);
    int b = connect_slot(&h, 11);

    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) == HUB_OK);
    assert(send(&h, a, STORAGE_RECORD_TYPE_LIGHT, 1) ==
           HUB_CLOSE_CONNECTION);
    assert(hub_connection_end(&h, a, HUB_END_REJECTED, 0) == HUB_OK);
    message(STORAGE_RECORD_TYPE_SOIL, 1, buf);
    assert(hub_connection_data(&h, b, buf, 5) == HUB_OK);
    assert(hub_connection_end(&h, b, HUB_END_EOF, 0) == HUB_OK);
    hub_set_time(&h, T0 + HUB_HEARTBEAT_PERIOD_NS, 0);
    assert(hub_timers(&h) == HUB_OK);
    assert(has(log, "event=heartbeat mono_ns=110000000000 connections=0 "
                    "next_sequence=3 buffered=1 stored_through=1 "
                    "light_received=2 light_accepted=1 light_rejected=1 "
                    "light_partial=0 soil_received=0 soil_accepted=0 "
                    "soil_rejected=0 soil_partial=0 unknown_received=0 "
                    "unknown_rejected=0 unknown_partial=1\n"));
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/* send_reading: one valid SIMULATED reading with a chosen capture time
 * and value on slot; the hub's status. */
static hub_status send_reading(hub *h, int slot, uint8_t type, uint32_t seq,
                               uint64_t mono_ns, uint32_t value)
{
    storage_record r;
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];

    memset(&r, 0, sizeof r);
    r.record_type = type;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.wall_clock_ns = WALL_NS + mono_ns;
    r.monotonic_ns = mono_ns;
    r.sensor_value = value;
    r.source_sequence = seq;
    assert(storage_record_encode(&r, buf) == STORAGE_RECORD_OK);
    return hub_connection_data(h, slot, buf, sizeof buf);
}

/* count_of: how many times s occurs in the text log. */
static unsigned count_of(FILE *log, const char *s)
{
    const char *p = read_text(log);
    unsigned n = 0;

    while ((p = strstr(p, s)) != NULL) {
        n++;
        p += strlen(s);
    }
    return n;
}

/* last_line_with: a copy of the last text line holding s, into out. */
static void last_line_with(FILE *log, const char *s, char *out, size_t cap)
{
    const char *p = read_text(log);
    const char *hit = NULL;
    const char *start;
    const char *end;

    while ((p = strstr(p, s)) != NULL) {
        hit = p;
        p += strlen(s);
    }
    assert(hit != NULL);
    start = hit;
    while (start > text && start[-1] != '\n') {
        start--;
    }
    end = strchr(hit, '\n');
    assert(end != NULL && (size_t)(end - start) < cap);
    memcpy(out, start, (size_t)(end - start));
    out[end - start] = '\0';
}

/*
 * test_advice_lines: an advice line with the first heartbeat, then only
 * every 60 s, and at close. With SIMULATED readings at the measured moist
 * reference (850) the soil is AT_MOIST_REF, never a reason to water, and
 * the line names every setting that is not calibrated.
 */
static void test_advice_lines(void)
{
    static hub h;
    char line[4096];
    FILE *log = open_hub(&h);
    int light = connect_slot(&h, 10);
    int soil = connect_slot(&h, 11);
    uint32_t i;

    /* At open: one advice line, nothing seen yet. */
    assert(count_of(log, "event=advice ") == 1);
    assert(has(log, "event=advice mono_ns=100000000000 trigger=timer "
                    "advice=NO_DATA "
                    "uncalibrated=light_target,soil_dry_threshold "
                    "light_status=NEVER_SEEN light=UNAVAILABLE "));
    assert(has(log, "soil_median_counts=none soil_readings_used=0 "
                    "soil_trend=UNKNOWN soil_trend_counts_per_hour=none "
                    "soil_last_wall_ns=none soil_clock_untrusted=none "));
    assert(has(log, " light_last_wall_ns=none light_clock_untrusted=none "));
    assert(has(log, " soil_moisture_estimate_pct=none "
                    "soil_moisture_band=none soil_moisture_refs=provisional "));

    /* Readings: light every 10 s and three soil readings of 850. */
    for (i = 1; i <= 6; i++) {
        hub_set_time(&h, T0 + i * 10 * SEC, 0);
        assert(send_reading(&h, light, STORAGE_RECORD_TYPE_LIGHT, i,
                            T0 + i * 10 * SEC, 336000) == HUB_OK);
        if (i % 2 == 0) {
            assert(send_reading(&h, soil, STORAGE_RECORD_TYPE_SOIL, i / 2,
                                T0 + i * 10 * SEC, 850) == HUB_OK);
        }
        assert(hub_timers(&h) == HUB_OK);
        /* The heartbeats at 10..50 s carry no advice line. */
        assert(count_of(log, "event=advice ") == (i < 6 ? 1u : 2u));
    }
    last_line_with(log, "event=advice ", line, sizeof line);
    assert(strstr(line, "mono_ns=160000000000 trigger=timer "
                        "advice=COLLECTING ") != NULL);
    /* All light so far is in the current hour (hour 0, T0 = 100 s): the
     * 24 h total of complete hours is 0, and 50 s of 336 lx is reported
     * apart: 336,000 x 50,000 / 3,600,000 = 4666 mlx-h. */
    assert(strstr(line, " light_status=OK light=INSUFFICIENT_DATA "
                        "light_mlx_hours_24h=0 light_coverage_pct_24h=0 "
                        "light_mlx_hours_this_hour=4666 ") != NULL);
    assert(strstr(line, " light_low_days=none ") != NULL);
    assert(strstr(line, " light_last_wall_ns=1700000160000000000 "
                        "light_clock_untrusted=0 light_ignored=0 ") != NULL);
    assert(strstr(line, " soil_status=OK soil=AT_MOIST_REF "
                        "soil_median_counts=850 soil_readings_used=3 ") != NULL);
    assert(strstr(line, " soil_air_ref_counts=322 "
                        "soil_moist_ref_counts=850 ") != NULL);
    /* The provisional estimate: (850 - 300) x 100 / 700 = 78.6 -> 79. */
    assert(strstr(line, " soil_moisture_estimate_pct=79 "
                        "soil_moisture_band=MOIST "
                        "soil_moisture_refs=provisional "
                        "soil_estimate_dry_ref_counts=300 "
                        "soil_estimate_wet_ref_counts=1000 ") != NULL);
    assert(strstr(line, " soil_moisture_note=\"Estimate: moist, or "
                        "recently watered.") != NULL);
    /* The default dry threshold (500) is set but not measured, so it is
     * still listed as not calibrated, with the unset light target. */
    assert(strstr(line, " uncalibrated=light_target,soil_dry_threshold ")
           != NULL);
    assert(strstr(line, "not a sign of overwatering") != NULL);
    assert(strstr(line, "cover under 80% of the last 24 complete hours")
           != NULL);
    assert(strstr(line, "advice=WATER") == NULL);
    /* The whole line fits: it ends with the trend note's quote. */
    assert(line[strlen(line) - 1] == '"');

    assert(hub_connection_end(&h, light, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_connection_end(&h, soil, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(count_of(log, "event=advice ") == 3);
    assert(has(log, "event=advice mono_ns=160000000000 trigger=close "));
    assert_every_line_simulated(log);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_advice_partial: with only the soil sensor sending, the advice is
 * SOIL_ONLY; the light sensor is named NEVER_SEEN, not judged. With the
 * probe in air (SIMULATED 322) it is CHECK_SOIL_PROBE.
 */
static void test_advice_partial(void)
{
    static hub h;
    char line[4096];
    FILE *log = open_hub(&h);
    int soil = connect_slot(&h, 11);
    uint32_t i;

    for (i = 1; i <= 3; i++) {
        hub_set_time(&h, T0 + i * SEC, 0);
        assert(send_reading(&h, soil, STORAGE_RECORD_TYPE_SOIL, i,
                            T0 + i * SEC, 850) == HUB_OK);
    }
    hub_set_time(&h, T0 + 60 * SEC, 0);
    assert(hub_timers(&h) == HUB_OK);
    last_line_with(log, "event=advice ", line, sizeof line);
    assert(strstr(line, " advice=SOIL_ONLY ") != NULL);
    assert(strstr(line, " light_status=NEVER_SEEN light=UNAVAILABLE ")
           != NULL);
    assert(strstr(line, "Light sensor unavailable") != NULL);

    for (i = 4; i <= 6; i++) {
        hub_set_time(&h, T0 + 60 * SEC + i * SEC, 0);
        assert(send_reading(&h, soil, STORAGE_RECORD_TYPE_SOIL, i,
                            T0 + 60 * SEC + i * SEC, 322) == HUB_OK);
    }
    hub_set_time(&h, T0 + 120 * SEC, 0);
    assert(hub_timers(&h) == HUB_OK);
    last_line_with(log, "event=advice ", line, sizeof line);
    assert(strstr(line, " advice=CHECK_SOIL_PROBE ") != NULL);
    assert(strstr(line, " soil=NEAR_AIR soil_median_counts=322 ") != NULL);

    assert(hub_connection_end(&h, soil, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_advice_restart_empty: after a restart on an existing log the
 * analysis starts empty; the stored readings are not replayed.
 */
static void test_advice_restart_empty(void)
{
    static hub h;
    FILE *log;

    first_run();   /* three light readings stored */
    assert(reopen_hub(&h, &log) == HUB_OK);
    assert(has(log, "event=advice mono_ns=101000000000 trigger=timer "
                    "advice=NO_DATA "));
    assert(has(log, " light_status=NEVER_SEEN "));
    assert(hub_close(&h) == HUB_OK);
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_advice_timing: advice rides on the heartbeat. A late hub_timers
 * gives one advice line, and the next is due 60 s after the missed due
 * time; it goes out with the first heartbeat at or after that time
 * (here the heartbeats run at 85, 95, ... 125 s, so 120 s becomes
 * 125 s). With a failed clock read the close line says the clock is
 * unavailable instead of advising: every age would be wrong.
 */
static void test_advice_timing(void)
{
    static hub h;
    FILE *log = open_hub(&h);   /* advice at T0; next due T0 + 60 s */

    hub_set_time(&h, T0 + 75 * SEC, 0);   /* late; heartbeat next at 85 */
    assert(hub_timers(&h) == HUB_OK);
    assert(count_of(log, "event=advice ") == 2);
    hub_set_time(&h, T0 + 115 * SEC, 0);  /* a heartbeat, advice not due */
    assert(hub_timers(&h) == HUB_OK);
    assert(count_of(log, "event=advice ") == 2);
    hub_set_time(&h, T0 + 120 * SEC, 0);  /* due, but no heartbeat yet */
    assert(hub_timers(&h) == HUB_OK);
    assert(count_of(log, "event=advice ") == 2);
    hub_set_time(&h, T0 + 125 * SEC, 0);  /* the next heartbeat */
    assert(hub_timers(&h) == HUB_OK);
    assert(count_of(log, "event=advice ") == 3);
    assert(has(log, "event=advice mono_ns=225000000000 trigger=timer "));

    hub_set_time(&h, 0, EINVAL);          /* a failed clock read */
    assert(hub_close(&h) == HUB_OK);
    assert(has(log, "event=advice mono_ns=none trigger=close advice=none "
                    "reason=clock_unavailable mono_errno=22\n"));
    assert(fclose(log) == 0);
    remove_temp();
}

/*
 * test_advice_wall_time_missing: a soil reading whose wall-clock read
 * failed (TIME_UNAVAILABLE, wall 0, monotonic time present) is still
 * used by the analysis, and its wall time is printed as none, never 0.
 */
static void test_advice_wall_time_missing(void)
{
    static hub h;
    char line[4096];
    storage_record r;
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    FILE *log = open_hub(&h);
    int soil = connect_slot(&h, 11);

    memset(&r, 0, sizeof r);
    r.record_type = STORAGE_RECORD_TYPE_SOIL;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED |
              STORAGE_FLAG_TIME_UNAVAILABLE;
    r.wall_clock_ns = 0;
    r.monotonic_ns = T0 + SEC;
    r.sensor_value = 850;
    r.source_sequence = 1;
    assert(storage_record_encode(&r, buf) == STORAGE_RECORD_OK);
    hub_set_time(&h, T0 + SEC, 0);
    assert(hub_connection_data(&h, soil, buf, sizeof buf) == HUB_OK);
    assert(hub_connection_end(&h, soil, HUB_END_EOF, 0) == HUB_OK);
    assert(hub_close(&h) == HUB_OK);
    last_line_with(log, "event=advice ", line, sizeof line);
    assert(strstr(line, " trigger=close ") != NULL);
    assert(strstr(line, " soil_status=OK soil=COLLECTING ") != NULL);
    assert(strstr(line, " soil_last_wall_ns=none soil_clock_untrusted=0 "
                        "soil_ignored=0 ") != NULL);
    assert(fclose(log) == 0);
    remove_temp();
}

/* test_names: stable text, and UNKNOWN for an out-of-range value. */
static void test_names(void)
{
    assert(strcmp(hub_status_name(HUB_STORAGE_FAILED),
                  "STORAGE_FAILED") == 0);
    assert(strcmp(hub_status_name((hub_status)99), "UNKNOWN") == 0);
    assert(strcmp(hub_end_reason_name(HUB_END_DRAIN_LIMIT),
                  "DRAIN_LIMIT") == 0);
    assert(strcmp(hub_end_reason_name((hub_end_reason)99), "UNKNOWN") == 0);
    assert(strcmp(hub_log_file_name(0), "plant-0000000000000001.log") == 0);
    assert(strcmp(hub_log_file_name(1),
                  "SIMULATED-plant-0000000000000001.log") == 0);
}

/* main: run every SIMULATED hub core test; abort on the first failure. */
int main(void)
{
    test_open_start();
    test_two_sensors_shared_numbering();
    test_bad_sender();
    test_connection_rules();
    test_partial_and_unknown();
    test_connection_limit();
    test_flush_without_readings();
    test_batch_full();
    test_write_failure_on_age_flush();
    test_sync_failure_on_full_batch();
    test_close_failures();
    test_open_failure();
    test_writer_open_failure();
    test_restart_continues();
    test_restart_time_after_recovery();
    test_restart_after_torn_write();
    test_restart_refused();
    test_text_log_failure();
    test_storage_loss_after_log_failure();
    test_sync_time();
    test_possible_gap();
    test_heartbeat_counts();
    test_advice_lines();
    test_advice_partial();
    test_advice_restart_empty();
    test_advice_timing();
    test_advice_wall_time_missing();
    test_names();

    puts("SIMULATED hub core tests passed (hand-built messages, fake "
         "monotonic times; real log files in a temporary directory, "
         "scripted write/sync/close failures; no sensor or socket used)");
    return 0;
}
