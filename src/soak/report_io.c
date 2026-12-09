/*
 * src/soak/report_io.c: Reads the soak report's text logs line by line and
 * storage files record by record into a soak_report, recording each file's
 * outcome.
 */

#define _POSIX_C_SOURCE 200809L   /* getline */

#include "soak/report_io.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

/* soak_report_read_log: see report_io.h. */
int soak_report_read_log(soak_report *r, soak_report_input in,
                         const char *path)
{
    FILE *f;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    int err = 0;

    errno = 0;
    f = fopen(path, "r");
    if (f == NULL) {
        err = errno != 0 ? errno : EIO;
        soak_report_log_file(r, in, path, err);
        return err;
    }
    for (;;) {
        errno = 0;
        n = getline(&line, &cap, f);
        if (n < 0) {
            if (ferror(f)) {
                err = errno != 0 ? errno : EIO;
            } else if (errno == ENOMEM) {
                err = ENOMEM;
            }
            break;
        }
        if (n > 0 && line[n - 1] == '\n') {
            n--;
        }
        err = soak_report_line(r, in, line, (size_t)n);
        if (err != 0) {
            break;
        }
    }
    free(line);
    if (fclose(f) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    if (err != ENOMEM) {
        soak_report_log_file(r, in, path, err);
    }
    return err;
}

/* soak_report_read_store: see report_io.h. */
int soak_report_read_store(soak_report *r, const char *path)
{
    uint8_t buf[STORAGE_RECORD_SIZE_BYTES];
    storage_record rec;
    uint64_t records = 0;
    uint64_t bad = 0;
    uint64_t tail = 0;
    FILE *f;
    int err = 0;

    errno = 0;
    f = fopen(path, "rb");
    if (f == NULL) {
        err = errno != 0 ? errno : EIO;
        soak_report_store_file(r, path, 0, 0, 0, err);
        return err;
    }
    for (;;) {
        size_t n;

        errno = 0;
        n = fread(buf, 1, sizeof buf, f);
        if (n < sizeof buf) {
            if (ferror(f)) {
                err = errno != 0 ? errno : EIO;
            }
            tail = n;
            break;
        }
        /* As storage-dump: a record that does not decode, or of a type it
         * does not know, is bad. */
        if (storage_record_decode(buf, &rec) != STORAGE_RECORD_OK ||
            rec.record_type < STORAGE_RECORD_TYPE_LIGHT ||
            rec.record_type > STORAGE_RECORD_TYPE_START) {
            soak_report_bad_record(r);
            bad++;
            continue;
        }
        err = soak_report_record(r, &rec);
        if (err != 0) {
            break;
        }
        records++;
    }
    if (fclose(f) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    if (err != ENOMEM) {
        soak_report_store_file(r, path, records, bad, tail, err);
    }
    return err;
}
