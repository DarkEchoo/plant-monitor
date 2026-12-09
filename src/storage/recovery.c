/*
 * src/storage/recovery.c: Storage log recovery: scan a log file record by
 * record, keep damaged records followed by valid ones, cut a short damaged
 * end with ftruncate, fdatasync, and refuse anything a torn write cannot
 * explain. System calls go through log_writer_sys.h. Rules:
 * storage/recovery.h.
 */

#define _POSIX_C_SOURCE 200809L

#include "storage/recovery.h"
#include "log_writer_sys.h"

#include <errno.h>
#include <string.h>

/* result: build a result (the writer's result type, reused). */
static storage_log_result result(storage_log_status status,
                                 storage_log_stage stage, int os_errno)
{
    storage_log_result r = {status, stage, os_errno};
    return r;
}

/* refused: a result with no failing system call. */
static storage_log_result refused(storage_log_status status)
{
    return result(status, STORAGE_LOG_STAGE_NONE, 0);
}

/*
 * read_record: read the 48 bytes at offset, retrying EINTR and short
 * reads. Returns 0, -1 with errno set, or 1 if the file ended first (it
 * is shorter than fstat said).
 */
static int read_record(const storage_log_sys *sys, int fd, uint64_t offset,
                       uint8_t out[STORAGE_RECORD_SIZE_BYTES])
{
    size_t got = 0;

    while (got < STORAGE_RECORD_SIZE_BYTES) {
        ssize_t n = sys->pread(fd, out + got, STORAGE_RECORD_SIZE_BYTES - got,
                               (off_t)(offset + got));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return 1;
        }
        got += (size_t)n;
    }
    return 0;
}

/*
 * scan: read every whole record and fill the report's counts, kept_bytes
 * and last_valid_sequence. Damaged records are held as pending until a
 * valid record shows they were in the middle. Read-only.
 */
static storage_log_result scan(const storage_log_sys *sys, int fd,
                               uint64_t first_sequence, int simulated,
                               storage_recovery_report *rep)
{
    uint64_t whole = rep->size_bytes / STORAGE_RECORD_SIZE_BYTES;
    uint64_t pending = 0;          /* damaged since the last valid one */
    uint64_t pending_first = 0;    /* index of the first of them */
    uint64_t i;

    if (whole > UINT64_MAX - first_sequence) {
        return refused(STORAGE_LOG_SEQUENCE);   /* no next sequence */
    }
    for (i = 0; i < whole; i++) {
        uint8_t buf[STORAGE_RECORD_SIZE_BYTES];
        uint64_t offset = i * STORAGE_RECORD_SIZE_BYTES;
        storage_record rec;
        int rc = read_record(sys, fd, offset, buf);

        if (rc < 0) {
            return result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_READ, errno);
        }
        if (rc > 0) {
            return refused(STORAGE_LOG_MISALIGNED);  /* shrank while read */
        }
        if (storage_record_decode(buf, &rec) != STORAGE_RECORD_OK) {
            if (pending++ == 0) {
                pending_first = i;
            }
            continue;
        }
        /* It decodes, so a torn write cannot explain a problem here. */
        rep->refused_offset_bytes = offset;
        if (!storage_log_record_is_known(&rec)) {
            return refused(STORAGE_LOG_BAD_RECORD);
        }
        if (((rec.flags & STORAGE_FLAG_SIMULATED) != 0) != simulated) {
            return refused(STORAGE_LOG_SIMULATED_MISMATCH);
        }
        if (rec.sequence != first_sequence + i) {
            return refused(STORAGE_LOG_OUT_OF_PLACE);
        }
        rep->refused_offset_bytes = 0;
        if (pending > 0) {
            if (rep->skipped_records == 0) {
                rep->first_skipped_offset_bytes =
                    pending_first * STORAGE_RECORD_SIZE_BYTES;
            }
            rep->skipped_records += pending;
            pending = 0;
        }
        rep->valid_records++;
        rep->last_valid_sequence = rec.sequence;
        rep->kept_bytes = offset + STORAGE_RECORD_SIZE_BYTES;
    }
    return refused(STORAGE_LOG_OK);
}

/*
 * settle: cut the damaged end with ftruncate (EINTR retried) if there is
 * one, then fdatasync the file, so the records kept, including any
 * written but not synced before a crash, are durable before the writer
 * appends after them. removed_bytes is set only once both succeeded.
 */
static storage_log_result settle(const storage_log_sys *sys, int fd,
                                 storage_recovery_report *rep)
{
    int rc;

    if (rep->kept_bytes < rep->size_bytes) {
        do {
            rc = sys->ftruncate(fd, (off_t)rep->kept_bytes);
        } while (rc != 0 && errno == EINTR);
        if (rc != 0) {
            return result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_TRUNCATE,
                          errno);
        }
    }
    if (sys->fdatasync(fd) != 0) {
        return result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_SYNC, errno);
    }
    rep->removed_bytes = rep->size_bytes - rep->kept_bytes;
    return refused(STORAGE_LOG_OK);
}

/*
 * storage_log_recover_sys: open the file (closing the directory at once:
 * nothing is renamed or created that the writer's open will not sync),
 * scan it, refuse what a torn write cannot explain, cut the damaged end
 * and sync what is kept, then close. A cleanup close error after an earlier error is not
 * reported, because the earlier error is the cause.
 */
storage_log_result storage_log_recover_sys(const char *dir_path,
                                           const char *file_name,
                                           uint64_t first_sequence,
                                           int simulated,
                                           storage_recovery_report *report,
                                           const storage_log_sys *sys)
{
    storage_log_result r;
    struct stat st;
    int dir_fd;
    int fd;

    if (dir_path == NULL || file_name == NULL || report == NULL ||
        sys == NULL) {
        return refused(STORAGE_LOG_ARGUMENT);
    }
    memset(report, 0, sizeof *report);
    simulated = simulated != 0;
    if (storage_log_name_is_simulated(file_name) != simulated) {
        return refused(STORAGE_LOG_SIMULATED_MISMATCH);
    }

    dir_fd = sys->open_dir(dir_path);
    if (dir_fd < 0) {
        return result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_OPEN_DIR,
                      errno);
    }
    fd = sys->open_append_at(dir_fd, file_name);
    if (fd < 0) {
        r = result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_OPEN_FILE, errno);
        (void)sys->close(dir_fd);
        return r;
    }
    if (sys->close(dir_fd) != 0) {
        r = result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_CLOSE_DIR, errno);
        goto close_file;
    }
    if (sys->fstat(fd, &st) != 0) {
        r = result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_STAT, errno);
        goto close_file;
    }
    if (st.st_size < 0) {
        r = refused(STORAGE_LOG_MISALIGNED);
        goto close_file;
    }
    report->size_bytes = (uint64_t)st.st_size;

    r = scan(sys, fd, first_sequence, simulated, report);
    if (r.status != STORAGE_LOG_OK) {
        goto close_file;
    }
    if (report->size_bytes > 0 && report->valid_records == 0) {
        r = refused(STORAGE_LOG_NO_VALID_RECORD);
        goto close_file;
    }
    if (report->size_bytes - report->kept_bytes >
        STORAGE_RECOVERY_MAX_REMOVED_BYTES) {
        r = refused(STORAGE_LOG_DAMAGE_TOO_LONG);
        goto close_file;
    }
    if (report->size_bytes > 0) {
        r = settle(sys, fd, report);
        if (r.status != STORAGE_LOG_OK) {
            goto close_file;
        }
    }
    report->next_sequence =
        first_sequence + report->kept_bytes / STORAGE_RECORD_SIZE_BYTES;
    if (sys->close(fd) != 0) {
        return result(STORAGE_LOG_OS_ERROR, STORAGE_LOG_STAGE_CLOSE_FILE,
                      errno);
    }
    return r;

close_file:
    (void)sys->close(fd);
    return r;
}

/* storage_log_recover: storage_log_recover_sys with the real calls. */
storage_log_result storage_log_recover(const char *dir_path,
                                       const char *file_name,
                                       uint64_t first_sequence,
                                       int simulated,
                                       storage_recovery_report *report)
{
    return storage_log_recover_sys(dir_path, file_name, first_sequence,
                                   simulated, report, &storage_log_real_sys);
}
