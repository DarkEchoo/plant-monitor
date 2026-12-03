#ifndef SOAK_REPORT_IO_H
#define SOAK_REPORT_IO_H

#include "soak/report.h"

/*
 * Reading the soak report's input files into a soak_report. Each call
 * also records the file's outcome in the report (soak_report_log_file or
 * soak_report_store_file), so a missing or unreadable input shows in the
 * report instead of being skipped.
 *
 * Returns 0, ENOMEM (stop: the report is incomplete), or the errno of a
 * failed open or read (recorded; the report can still be written).
 */

/* soak_report_read_log: every line of a text log. A last line without a
 * newline is still read. */
int soak_report_read_log(soak_report *r, soak_report_input in,
                         const char *path);

/* soak_report_read_store: every 48-byte record of one storage log file;
 * the bytes after the last whole record are counted as tail bytes. */
int soak_report_read_store(soak_report *r, const char *path);

#endif
