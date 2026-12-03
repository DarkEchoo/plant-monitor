#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "storage/log_writer.h"
#include "storage/record.h"
#include "storage/recovery.h"
#include "../src/storage/log_writer_sys.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for storage recovery (storage/recovery.h). Every record is built
 * by the test; none is a measurement, and no sensor is used. Each test
 * writes a real log file in a fresh mkdtemp directory, damages it on
 * purpose, recovers it, and reads the bytes back. Syscall failures come
 * from a table that calls the real syscalls but fails, interrupts or
 * shortens them on request.
 */

#define REC STORAGE_RECORD_SIZE_BYTES
#define PATH_CAP 512
#define FILE_CAP (64 * REC)
#define FD_SCAN_MAX 1024
#define NAME "plant-0000000000000001.log"
#define SIM_NAME "SIMULATED-plant-0000000000000001.log"

static char temp_dir[PATH_CAP];

/* ---- a real syscall table that fails on request ---- */

static struct {
    int open_dir_errno;     /* nonzero: open_dir fails */
    int pread_errno;        /* nonzero: every pread fails */
    int pread_eintr;        /* first n preads fail with EINTR */
    size_t pread_chunk;     /* nonzero: each pread returns at most this */
    int ftruncate_errno;    /* nonzero: ftruncate fails (file unchanged) */
    int ftruncate_eintr;    /* first n ftruncates fail with EINTR */
    int fdatasync_errno;    /* nonzero: fdatasync fails */
    int close_file_errno;   /* nonzero: closing the log file fails */
    int log_fd;
    unsigned preads;
    unsigned ftruncates;
    unsigned syncs;
} fault;

/* fault_open_dir: fail with open_dir_errno, else the real call. */
static int fault_open_dir(const char *path)
{
    if (fault.open_dir_errno != 0) {
        errno = fault.open_dir_errno;
        return -1;
    }
    return storage_log_real_sys.open_dir(path);
}

/* fault_open_append_at: the real call; remember the log's fd. */
static int fault_open_append_at(int dir_fd, const char *name)
{
    fault.log_fd = storage_log_real_sys.open_append_at(dir_fd, name);
    return fault.log_fd;
}

/* fault_pread: EINTR, fail, or the real pread cut to pread_chunk. */
static ssize_t fault_pread(int fd, void *buf, size_t len, off_t offset)
{
    fault.preads++;
    if (fault.pread_eintr > 0) {
        fault.pread_eintr--;
        errno = EINTR;
        return -1;
    }
    if (fault.pread_errno != 0) {
        errno = fault.pread_errno;
        return -1;
    }
    if (fault.pread_chunk != 0 && len > fault.pread_chunk) {
        len = fault.pread_chunk;
    }
    return storage_log_real_sys.pread(fd, buf, len, offset);
}

/* fault_ftruncate: EINTR, fail, or the real call. */
static int fault_ftruncate(int fd, off_t len)
{
    fault.ftruncates++;
    if (fault.ftruncate_eintr > 0) {
        fault.ftruncate_eintr--;
        errno = EINTR;
        return -1;
    }
    if (fault.ftruncate_errno != 0) {
        errno = fault.ftruncate_errno;
        return -1;
    }
    return storage_log_real_sys.ftruncate(fd, len);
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

/* fault_close: really close; then report close_file_errno for the log. */
static int fault_close(int fd)
{
    int rc = storage_log_real_sys.close(fd);

    if (rc == 0 && fd == fault.log_fd && fault.close_file_errno != 0) {
        errno = fault.close_file_errno;
        return -1;
    }
    return rc;
}

static storage_log_sys fault_sys;

/* fault_reset: no failures; the table calls the real syscalls. */
static void fault_reset(void)
{
    memset(&fault, 0, sizeof fault);
    fault.log_fd = -1;
    fault_sys = storage_log_real_sys;
    fault_sys.open_dir = fault_open_dir;
    fault_sys.open_append_at = fault_open_append_at;
    fault_sys.pread = fault_pread;
    fault_sys.ftruncate = fault_ftruncate;
    fault_sys.fdatasync = fault_fdatasync;
    fault_sys.close = fault_close;
}

/* ---- files ---- */

/* make_temp_dir: a fresh, empty directory for one test. */
static void make_temp_dir(void)
{
    const char *base = getenv("TMPDIR");
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(temp_dir, sizeof temp_dir, "%s/recovery-test.XXXXXX",
                 base);
    assert(n > 0 && (size_t)n < sizeof temp_dir);
    assert(mkdtemp(temp_dir) != NULL);
}

/* path_of: temp_dir/name into buf. */
static void path_of(const char *name, char *buf, size_t size)
{
    int n = snprintf(buf, size, "%s/%s", temp_dir, name);

    assert(n > 0 && (size_t)n < size);
}

/* remove_temp: delete both possible log files, then the directory. */
static void remove_temp(void)
{
    char path[PATH_CAP];

    path_of(NAME, path, sizeof path);
    (void)unlink(path);
    path_of(SIM_NAME, path, sizeof path);
    (void)unlink(path);
    assert(rmdir(temp_dir) == 0);
}

/* write_bytes: replace temp_dir/name with len bytes of buf. */
static void write_bytes(const char *name, const uint8_t *buf, size_t len)
{
    char path[PATH_CAP];
    FILE *f;

    path_of(name, path, sizeof path);
    f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(buf, 1, len, f) == len);
    assert(fclose(f) == 0);
}

/* read_bytes: all of temp_dir/name into buf; its length. */
static size_t read_bytes(const char *name, uint8_t *buf, size_t cap)
{
    char path[PATH_CAP];
    FILE *f;
    size_t n;

    path_of(name, path, sizeof path);
    f = fopen(path, "rb");
    assert(f != NULL);
    n = fread(buf, 1, cap, f);
    assert(!ferror(f));
    assert(fgetc(f) == EOF);  /* the whole file fit in buf */
    assert(fclose(f) == 0);
    return n;
}

/* exists: temp_dir/name exists. */
static int exists(const char *name)
{
    char path[PATH_CAP];
    struct stat st;

    path_of(name, path, sizeof path);
    return stat(path, &st) == 0;
}

/* count_fds: open descriptors below FD_SCAN_MAX, to catch leaks. */
static int count_fds(void)
{
    int n = 0;
    int fd;

    for (fd = 0; fd < FD_SCAN_MAX; fd++) {
        n += fcntl(fd, F_GETFD) != -1;
    }
    return n;
}

/* ---- records ---- */

/*
 * record: test record at index i of a file starting at sequence 1:
 * index 0 is START, the rest alternate light and soil. simulated sets
 * the SIMULATED flag.
 */
static storage_record record(uint64_t i, int simulated)
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.sequence = 1 + i;
    r.flags = simulated ? STORAGE_FLAG_SIMULATED : 0;
    if (i == 0) {
        r.record_type = STORAGE_RECORD_TYPE_START;
    } else {
        r.record_type = i % 2 ? STORAGE_RECORD_TYPE_LIGHT
                              : STORAGE_RECORD_TYPE_SOIL;
        r.flags |= STORAGE_FLAG_VALID;
        r.sensor_value = (uint32_t)(1000 + i);
        r.source_sequence = (uint32_t)i;
    }
    r.wall_clock_ns = UINT64_C(1700000000000000000) + i;
    r.monotonic_ns = UINT64_C(5000000000) + i;
    return r;
}

/* build: n good records at indexes 0..n-1 into buf (the rest of buf is
 * filler, so a test can write a partial record past them); the byte
 * count. */
static size_t build(uint8_t *buf, size_t n, int simulated)
{
    size_t i;

    assert(n * REC <= FILE_CAP);
    memset(buf, 0xEE, FILE_CAP);
    for (i = 0; i < n; i++) {
        storage_record r = record(i, simulated);

        assert(storage_record_encode(&r, buf + i * REC) ==
               STORAGE_RECORD_OK);
    }
    return n * REC;
}

/* flip_crc: damage record i so it fails its CRC (one byte of value). */
static void flip_crc(uint8_t *buf, size_t i)
{
    buf[i * REC + 32] ^= 0x01;
}

/* ---- checks ---- */

/* expect: assert a result's status, stage and errno. */
static void expect(storage_log_result r, storage_log_status status,
                   storage_log_stage stage, int os_errno)
{
    assert(r.status == status);
    assert(r.stage == stage);
    assert(r.os_errno == os_errno);
}

/* recover: recover NAME (live, first sequence 1) through the fault
 * table, checking no descriptor is left open. */
static storage_log_result recover(storage_recovery_report *rep)
{
    int before = count_fds();
    storage_log_result r =
        storage_log_recover_sys(temp_dir, NAME, 1, 0, rep, &fault_sys);

    assert(count_fds() == before);
    return r;
}

/* expect_unchanged_refusal: recovery of buf[0..len) refuses with status
 * and leaves the file byte for byte as it was, never truncating. */
static void expect_unchanged_refusal(const uint8_t *buf, size_t len,
                                     storage_log_status status,
                                     storage_recovery_report *rep)
{
    uint8_t after[FILE_CAP + REC];

    write_bytes(NAME, buf, len);
    fault_reset();
    expect(recover(rep), status, STORAGE_LOG_STAGE_NONE, 0);
    assert(fault.ftruncates == 0 && fault.syncs == 0);
    assert(rep->removed_bytes == 0);
    assert(read_bytes(NAME, after, sizeof after) == len);
    assert(memcmp(after, buf, len) == 0);
}

/* expect_recovered: recovery of buf[0..len) succeeds, leaves exactly
 * the first kept_len bytes of buf, and continues at next_sequence. */
static void expect_recovered(const uint8_t *buf, size_t len, size_t kept_len,
                             uint64_t next_sequence,
                             storage_recovery_report *rep)
{
    uint8_t after[FILE_CAP + REC];

    write_bytes(NAME, buf, len);
    fault_reset();
    expect(recover(rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep->size_bytes == len);
    assert(rep->kept_bytes == kept_len);
    assert(rep->removed_bytes == len - kept_len);
    assert(rep->next_sequence == next_sequence);
    /* Truncate only when something is removed; sync any kept file, so
     * records written but not synced before a crash become durable. */
    assert(fault.ftruncates == (len != kept_len));
    assert(fault.syncs == (len != 0));
    assert(read_bytes(NAME, after, sizeof after) == kept_len);
    assert(memcmp(after, buf, kept_len) == 0);
}

/* ---- tests ---- */

/* test_missing_and_empty: no file, or an empty one, starts at first. */
static void test_missing_and_empty(void)
{
    storage_recovery_report rep;
    uint8_t buf[REC];

    make_temp_dir();
    fault_reset();
    expect(recover(&rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.size_bytes == 0 && rep.valid_records == 0);
    assert(rep.next_sequence == 1);
    assert(exists(NAME));   /* created empty, as the writer would */
    assert(fault.syncs == 0);
    assert(read_bytes(NAME, buf, sizeof buf) == 0);

    expect_recovered(buf, 0, 0, 1, &rep);
    assert(fault.preads == 0);
    remove_temp();
}

/* test_clean_file: whole valid records are kept untouched. */
static void test_clean_file(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 5, 0);
    expect_recovered(buf, len, len, 6, &rep);
    assert(rep.valid_records == 5 && rep.skipped_records == 0);
    assert(rep.last_valid_sequence == 5);
    remove_temp();
}

/* test_partial_tail: a partial record of every length 1..47 is cut. */
static void test_partial_tail(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t len;
    size_t k;

    make_temp_dir();
    len = build(buf, 4, 0);   /* the 4th becomes the partial record */
    for (k = 1; k < REC; k++) {
        expect_recovered(buf, 3 * REC + k, 3 * REC, 4, &rep);
        assert(rep.valid_records == 3 && rep.last_valid_sequence == 3);
    }
    (void)len;
    remove_temp();
}

/* test_damaged_end: a last record with a bad CRC, a bad magic, or all
 * zero bytes is cut, as is a run of them plus a partial record. */
static void test_damaged_end(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 4, 0);
    flip_crc(buf, 3);
    expect_recovered(buf, len, 3 * REC, 4, &rep);

    len = build(buf, 4, 0);
    buf[3 * REC] = 'X';   /* magic */
    expect_recovered(buf, len, 3 * REC, 4, &rep);

    len = build(buf, 4, 0);
    memset(buf + 3 * REC, 0, REC);
    expect_recovered(buf, len, 3 * REC, 4, &rep);

    /* Two damaged records and 10 bytes of a third. */
    len = build(buf, 6, 0);
    flip_crc(buf, 3);
    memset(buf + 4 * REC, 0, REC);
    expect_recovered(buf, 5 * REC + 10, 3 * REC, 4, &rep);
    assert(rep.skipped_records == 0 && rep.valid_records == 3);
    remove_temp();
}

/* test_damaged_middle: damaged records followed by a valid one are kept
 * and counted, every later record is kept, and numbering continues
 * from the last record; damage at the end is still cut. */
static void test_damaged_middle(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 6, 0);
    flip_crc(buf, 2);
    expect_recovered(buf, len, len, 7, &rep);
    assert(rep.valid_records == 5 && rep.skipped_records == 1);
    assert(rep.first_skipped_offset_bytes == 2 * REC);
    assert(rep.last_valid_sequence == 6);

    /* START itself damaged: still a middle record. */
    len = build(buf, 3, 0);
    memset(buf, 0, REC);
    expect_recovered(buf, len, len, 4, &rep);
    assert(rep.skipped_records == 1 && rep.first_skipped_offset_bytes == 0);

    /* Middle and end damage together. */
    len = build(buf, 6, 0);
    flip_crc(buf, 1);
    flip_crc(buf, 2);
    flip_crc(buf, 5);
    expect_recovered(buf, len + 5, 5 * REC, 6, &rep);
    assert(rep.skipped_records == 2 && rep.first_skipped_offset_bytes == REC);
    assert(rep.valid_records == 3 && rep.last_valid_sequence == 5);
    remove_temp();
}

/* test_damage_bound: a damaged end of one batch plus a partial record is
 * cut; one byte more is refused and the file left as it was. */
static void test_damage_bound(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t i;

    make_temp_dir();
    (void)build(buf, 1 + STORAGE_LOG_BATCH_RECORDS + 1, 0);
    for (i = 1; i <= STORAGE_LOG_BATCH_RECORDS + 1; i++) {
        flip_crc(buf, i);
    }
    expect_recovered(buf, REC + STORAGE_RECOVERY_MAX_REMOVED_BYTES, REC, 2,
                     &rep);
    assert(rep.removed_bytes == STORAGE_RECOVERY_MAX_REMOVED_BYTES);

    expect_unchanged_refusal(buf, REC + STORAGE_RECOVERY_MAX_REMOVED_BYTES + 1,
                             STORAGE_LOG_DAMAGE_TOO_LONG, &rep);
    assert(rep.kept_bytes == REC && rep.valid_records == 1);
    remove_temp();
}

/* test_no_valid_record: a non-empty file with no valid record is refused,
 * whether whole damaged records or only a partial one. */
static void test_no_valid_record(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];

    make_temp_dir();
    memset(buf, 0, 2 * REC);
    expect_unchanged_refusal(buf, 2 * REC, STORAGE_LOG_NO_VALID_RECORD, &rep);
    (void)build(buf, 1, 0);
    expect_unchanged_refusal(buf, 10, STORAGE_LOG_NO_VALID_RECORD, &rep);
    remove_temp();
}

/* test_out_of_place: a valid record whose sequence is not 1 + its index
 * is refused, with the record's offset. */
static void test_out_of_place(void)
{
    storage_recovery_report rep;
    storage_record r;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 4, 0);
    r = record(3, 0);
    r.sequence = 5;   /* skips 4 */
    assert(storage_record_encode(&r, buf + 3 * REC) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_OUT_OF_PLACE, &rep);
    assert(rep.refused_offset_bytes == 3 * REC);

    /* Even after damaged records, the index still counts them. */
    len = build(buf, 4, 0);
    flip_crc(buf, 1);
    r = record(2, 0);
    r.sequence = 2;   /* as if the damaged record took no number */
    assert(storage_record_encode(&r, buf + 2 * REC) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_OUT_OF_PLACE, &rep);
    assert(rep.refused_offset_bytes == 2 * REC);

    /* A file that does not start at first_sequence. */
    len = build(buf, 2, 0);
    r = record(0, 0);
    r.sequence = 7;
    assert(storage_record_encode(&r, buf) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_OUT_OF_PLACE, &rep);
    assert(rep.refused_offset_bytes == 0);
    remove_temp();
}

/* test_unexplained_records: a record that decodes but has an unknown
 * type, a reserved flag, or the other mode's flag is refused. */
static void test_unexplained_records(void)
{
    storage_recovery_report rep;
    storage_record r;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 3, 0);
    r = record(1, 0);
    r.record_type = STORAGE_RECORD_TYPE_START + 1;
    assert(storage_record_encode(&r, buf + REC) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_BAD_RECORD, &rep);
    assert(rep.refused_offset_bytes == REC);

    len = build(buf, 3, 0);
    r = record(2, 0);
    r.flags |= UINT16_C(0x0010);   /* reserved bit 4 */
    assert(storage_record_encode(&r, buf + 2 * REC) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_BAD_RECORD, &rep);

    len = build(buf, 3, 0);
    r = record(2, 1);              /* SIMULATED in a live file */
    assert(storage_record_encode(&r, buf + 2 * REC) == STORAGE_RECORD_OK);
    expect_unchanged_refusal(buf, len, STORAGE_LOG_SIMULATED_MISMATCH, &rep);
    assert(rep.refused_offset_bytes == 2 * REC);
    remove_temp();
}

/* test_simulated_mode: a SIMULATED file recovers in SIMULATED mode; the
 * name must match the mode before any system call. */
static void test_simulated_mode(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    uint8_t after[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 3, 1);
    write_bytes(SIM_NAME, buf, len + 7);
    fault_reset();
    expect(storage_log_recover_sys(temp_dir, SIM_NAME, 1, 1, &rep,
                                   &fault_sys),
           STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.removed_bytes == 7 && rep.next_sequence == 4);
    assert(read_bytes(SIM_NAME, after, sizeof after) == len);

    fault_reset();
    expect(storage_log_recover_sys(temp_dir, NAME, 1, 1, &rep, &fault_sys),
           STORAGE_LOG_SIMULATED_MISMATCH, STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_recover_sys(temp_dir, SIM_NAME, 1, 0, &rep,
                                   &fault_sys),
           STORAGE_LOG_SIMULATED_MISMATCH, STORAGE_LOG_STAGE_NONE, 0);
    assert(!exists(NAME));   /* refused before opening anything */
    remove_temp();
}

/* test_idempotent_and_writer_continues: a second recovery changes
 * nothing, and the writer opens at the next sequence and appends. */
static void test_idempotent_and_writer_continues(void)
{
    static storage_log_writer w;
    storage_recovery_report rep;
    storage_record r;
    uint8_t buf[FILE_CAP];
    uint8_t after[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 5, 0);
    flip_crc(buf, 2);
    flip_crc(buf, 4);
    expect_recovered(buf, len + 20, 4 * REC, 5, &rep);
    fault_reset();
    expect(recover(&rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.removed_bytes == 0 && rep.next_sequence == 5);
    assert(fault.ftruncates == 0 && fault.syncs == 1);

    expect(storage_log_open(&w, temp_dir, NAME, rep.next_sequence, 0),
           STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    r = record(4, 0);
    expect(storage_log_append(&w, &r, 0), STORAGE_LOG_OK,
           STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_close(&w), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    (void)build(buf, 5, 0);
    flip_crc(buf, 2);
    assert(read_bytes(NAME, after, sizeof after) == 5 * REC);
    assert(memcmp(after, buf, 5 * REC) == 0);
    remove_temp();
}

/* test_arguments: NULL arguments, and a first sequence that leaves no
 * room for the file's records, are refused. */
static void test_arguments(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    size_t len;

    make_temp_dir();
    expect(storage_log_recover(NULL, NAME, 1, 0, &rep),
           STORAGE_LOG_ARGUMENT, STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_recover(temp_dir, NULL, 1, 0, &rep),
           STORAGE_LOG_ARGUMENT, STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_recover(temp_dir, NAME, 1, 0, NULL),
           STORAGE_LOG_ARGUMENT, STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_recover_sys(temp_dir, NAME, 1, 0, &rep, NULL),
           STORAGE_LOG_ARGUMENT, STORAGE_LOG_STAGE_NONE, 0);
    assert(!exists(NAME));

    len = build(buf, 1, 0);
    write_bytes(NAME, buf, len);
    expect(storage_log_recover(temp_dir, NAME, UINT64_MAX, 0, &rep),
           STORAGE_LOG_SEQUENCE, STORAGE_LOG_STAGE_NONE, 0);
    expect(storage_log_recover(temp_dir, NAME, 1, 0, &rep),
           STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.next_sequence == 2);
    remove_temp();
}

/* test_syscall_failures: each failure is reported with its stage and
 * errno and leaks no descriptor. A failed read or ftruncate leaves the
 * file whole; a failed fdatasync after the cut is reported (removed
 * stays 0), and the next start finds a clean file and syncs it again. */
static void test_syscall_failures(void)
{
    storage_recovery_report rep;
    uint8_t buf[FILE_CAP];
    uint8_t after[FILE_CAP];
    size_t len;

    make_temp_dir();
    len = build(buf, 3, 0);

    fault_reset();
    fault.open_dir_errno = EACCES;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_OPEN_DIR,
           EACCES);

    write_bytes(NAME, buf, len + 5);
    fault_reset();
    fault.pread_errno = EIO;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_READ, EIO);
    assert(fault.ftruncates == 0);
    assert(read_bytes(NAME, after, sizeof after) == len + 5);

    /* EINTR and short reads are retried to the same result. */
    fault_reset();
    fault.pread_eintr = 3;
    fault.pread_chunk = 7;
    expect(recover(&rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.valid_records == 3 && rep.removed_bytes == 5);
    assert(read_bytes(NAME, after, sizeof after) == len);

    write_bytes(NAME, buf, len + 5);
    fault_reset();
    fault.ftruncate_errno = EIO;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_TRUNCATE,
           EIO);
    assert(fault.syncs == 0 && rep.removed_bytes == 0);
    assert(read_bytes(NAME, after, sizeof after) == len + 5);

    fault_reset();
    fault.ftruncate_eintr = 2;
    expect(recover(&rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(fault.ftruncates == 3 && rep.removed_bytes == 5);

    write_bytes(NAME, buf, len + 5);
    fault_reset();
    fault.fdatasync_errno = EIO;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_SYNC, EIO);
    assert(rep.removed_bytes == 0);   /* not reported as safely removed */
    assert(read_bytes(NAME, after, sizeof after) == len);   /* cut, unsynced */
    fault_reset();
    expect(recover(&rep), STORAGE_LOG_OK, STORAGE_LOG_STAGE_NONE, 0);
    assert(rep.removed_bytes == 0 && fault.syncs == 1);

    /* A clean file's sync failing is reported too. */
    write_bytes(NAME, buf, len);
    fault_reset();
    fault.fdatasync_errno = EIO;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_SYNC, EIO);
    assert(fault.ftruncates == 0);

    write_bytes(NAME, buf, len + 5);
    fault_reset();
    fault.close_file_errno = EIO;
    expect(recover(&rep), STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_CLOSE_FILE,
           EIO);
    remove_temp();
}

/* main: run every recovery test; abort on the first failure. */
int main(void)
{
    test_missing_and_empty();
    test_clean_file();
    test_partial_tail();
    test_damaged_end();
    test_damaged_middle();
    test_damage_bound();
    test_no_valid_record();
    test_out_of_place();
    test_unexplained_records();
    test_simulated_mode();
    test_idempotent_and_writer_continues();
    test_arguments();
    test_syscall_failures();

    puts("storage recovery tests passed (test-built records damaged on "
         "purpose; temporary files and SIMULATED syscall failures; no "
         "sensor used)");
    return 0;
}
