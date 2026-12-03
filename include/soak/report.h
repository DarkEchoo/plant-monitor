#ifndef SOAK_REPORT_H
#define SOAK_REPORT_H

#include "storage/record.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * The 48-hour soak report (docs/design.md, "48-hour test records" and
 * "Sample-to-storage latency"). It reads the soak recorder's log, the hub
 * and capture text logs and the storage log files, and writes one report.
 * It only reads; it sets no pass/fail limits (the team has not set them).
 *
 * The inputs are fed in a line or a record at a time (soak/report_io.h
 * reads the files), so the analysis is tested with plain strings.
 *
 * Every output line is "<DATA> report=<section> key=value ...". DATA is
 * SIMULATED if any input line or record was SIMULATED and none was LIVE,
 * MIXED if both were seen, LIVE if only LIVE, UNKNOWN if neither. A value
 * the inputs do not give is "unknown" or "none", never 0. Lists print at
 * most SOAK_REPORT_LIST_MAX entries; their totals are always complete.
 *
 * Sections, in order: inputs, run, recorder (+ recorder_gap), process
 * (+ instance, missing_period), runs (+ exit), storage, recovery
 * (+ recovery_event), readings, losses (+ not_stored, detected_gap,
 * time_gap), latency, counts, cross_check, finding, summary.
 *
 * Times are CLOCK_MONOTONIC. A sensor's capture times are compared with
 * the hub's and the recorder's only when the hub and that capture logged
 * the recorder's boot ID in every run. Otherwise its time gaps, latency
 * and lost/unknown split are unknown: reason=boot if any boot ID differs
 * (a reboot), reason=boot_id_missing if one was not logged.
 *
 * Joining samples to stored records needs both the capture log and the
 * storage files: if either is missing or failed, the join, the losses
 * and latency are "unknown" (latency reason=no_store without storage).
 */

#define SOAK_REPORT_LIST_MAX 50
#define SOAK_REPORT_INSTANCE_MAX 64     /* per role; more are counted */
#define SOAK_REPORT_DEFAULT_LIGHT_NS UINT64_C(10000000000)   /* proposed */
#define SOAK_REPORT_DEFAULT_SOIL_NS UINT64_C(60000000000)    /* proposed */

typedef enum soak_report_input {
    SOAK_INPUT_RECORDER = 0,
    SOAK_INPUT_HUB,
    SOAK_INPUT_LIGHT,
    SOAK_INPUT_SOIL,
    SOAK_INPUT_COUNT
} soak_report_input;

typedef struct soak_report soak_report;

/* soak_report_create: an empty report with the planned sampling
 * intervals (nonzero). NULL with errno ENOMEM or EINVAL. */
soak_report *soak_report_create(uint64_t light_interval_ns,
                                uint64_t soil_interval_ns);

/* soak_report_destroy: free r (NULL is fine). */
void soak_report_destroy(soak_report *r);

/* soak_report_log_file: the outcome of reading one text log (err 0 when
 * read whole). Shown in the inputs section; an error is a finding. */
void soak_report_log_file(soak_report *r, soak_report_input in,
                          const char *path, int err);

/* soak_report_line: one complete line of an input (no newline). Returns
 * 0 or ENOMEM. */
int soak_report_line(soak_report *r, soak_report_input in, const char *line,
                     size_t len);

/* soak_report_record: one storage record that decoded (in file order,
 * files in sequence order). Returns 0 or ENOMEM. */
int soak_report_record(soak_report *r, const storage_record *rec);

/* soak_report_bad_record: a 48-byte record that did not decode. */
void soak_report_bad_record(soak_report *r);

/* soak_report_store_file: the outcome of reading one storage file. */
void soak_report_store_file(soak_report *r, const char *path,
                            uint64_t records, uint64_t bad,
                            uint64_t tail_bytes, int err);

/* soak_report_write: analyze and write the report. Returns 0, ENOMEM, or
 * EIO if out failed. */
int soak_report_write(soak_report *r, FILE *out);

/* soak_report_input_failed: nonzero if any input could not be read. */
int soak_report_input_failed(const soak_report *r);

#endif
