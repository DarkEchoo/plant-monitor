#ifndef STORAGE_RECOVERY_H
#define STORAGE_RECOVERY_H

#include "storage/log_writer.h"

#include <stdint.h>

/*
 * Recovery of one log file before the writer reopens it; see "Recovery"
 * in docs/design.md. It reuses the writer's record checks and syscall
 * table, and leaves a file that storage_log_open accepts.
 *
 * The file's records are read one at a time. Record i (from 0) is VALID
 * if it decodes (magic, version, CRC), has a known type and flags, has
 * the hub's SIMULATED flag, and carries sequence first_sequence + i: the
 * writer gives every record the next sequence, so in a file it wrote
 * that always holds. A record that fails to decode is DAMAGED.
 *
 * - DAMAGED records followed by a VALID one are kept in place and
 *   counted as skipped; the records after them are kept.
 * - The damaged end (DAMAGED records after the last VALID one, plus a
 *   partial record) is removed with ftruncate.
 * - A non-empty file is then fdatasync'd, even if nothing was removed:
 *   after a crash, records written but never synced are still readable
 *   from the page cache, and must be durable before the writer appends
 *   after them. This does not help after an earlier failed fdatasync:
 *   the kernel may have dropped those pages already, so the hub's logged
 *   unsaved range stays unknown.
 * - The next sequence continues the file's numbering: first_sequence
 *   plus the records kept.
 *
 * Refused, with the file unchanged, because a torn write cannot explain
 * them (the cause must be investigated, not deleted):
 * - a record that decodes but has an unknown type or reserved flag
 *   (STORAGE_LOG_BAD_RECORD), the other SIMULATED flag
 *   (STORAGE_LOG_SIMULATED_MISMATCH) or the wrong sequence
 *   (STORAGE_LOG_OUT_OF_PLACE); refused_offset_bytes says where;
 * - a non-empty file with no VALID record (STORAGE_LOG_NO_VALID_RECORD):
 *   START is synced first, so a file we wrote has at least one;
 * - a damaged end longer than STORAGE_RECOVERY_MAX_REMOVED_BYTES
 *   (STORAGE_LOG_DAMAGE_TOO_LONG): the writer syncs every batch and stops
 *   after a failed sync, so a crash can tear at most the last batch.
 *
 * A missing file is created empty (as the writer would) and needs no
 * recovery. Recovery does not log; the caller (the hub) logs the report.
 */

/* One batch plus a partial record: the most a torn write can leave. */
#define STORAGE_RECOVERY_MAX_REMOVED_BYTES \
    (STORAGE_LOG_BATCH_BYTES + STORAGE_RECORD_SIZE_BYTES - 1)

typedef struct {
    uint64_t size_bytes;            /* file size found */
    uint64_t kept_bytes;            /* bytes up to the end of the last
                                       VALID record; the damaged end
                                       starts here */
    uint64_t removed_bytes;         /* truncated; 0 unless it succeeded */
    uint64_t valid_records;
    uint64_t skipped_records;       /* DAMAGED, kept in place */
    uint64_t first_skipped_offset_bytes;  /* if skipped_records > 0 */
    uint64_t refused_offset_bytes;  /* record that caused a refusal */
    uint64_t last_valid_sequence;   /* if valid_records > 0 */
    uint64_t next_sequence;         /* set when recovery succeeds */
} storage_recovery_report;

/*
 * storage_log_recover: recover dir_path/file_name, whose first record
 * must carry first_sequence, for a writer in mode simulated. Fills
 * *report as far as the scan got, and on STORAGE_LOG_OK sets
 * report->next_sequence for storage_log_open. Every descriptor opened
 * here is closed before it returns.
 */
storage_log_result storage_log_recover(const char *dir_path,
                                       const char *file_name,
                                       uint64_t first_sequence,
                                       int simulated,
                                       storage_recovery_report *report);

#endif
