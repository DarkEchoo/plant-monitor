#include "soak/kv.h"
#include "soak/report.h"
#include "soak/report_io.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * plant-soak-report: read the soak recorder's log, the hub and capture
 * logs and the storage files, and write the report (soak/report.h) to
 * stdout. It only reads its inputs. Exit status: 0 when the report was
 * written from every given input, 1 when an input or the output failed
 * (the report is still written when it can be), 2 for a usage error.
 */

#define STORE_MAX 256
#define INTERVAL_S_MAX UINT64_C(86400)

/* usage: the help text. */
static void usage(FILE *out, const char *program)
{
    fprintf(out,
            "usage: %s [--recorder-log FILE] [--hub-log FILE] "
            "[--light-log FILE]\n"
            "       [--soil-log FILE] [--store FILE]... "
            "[--light-interval-s N] [--soil-interval-s N]\n"
            "Report on a soak run from its logs and storage files. Give the "
            "storage\nfiles in sequence order. Intervals default to 10 s "
            "(light) and 60 s (soil).\n", program);
}

/* parse_interval_s: a whole number of seconds, 1..86400, as ns. */
static int parse_interval_s(const char *text, uint64_t *ns)
{
    uint64_t s;

    if (!soak_kv_parse_u64(text, text + strlen(text), &s) || s == 0 ||
        s > INTERVAL_S_MAX) {
        return 0;
    }
    *ns = s * UINT64_C(1000000000);
    return 1;
}

/* main: parse the arguments, read every input, write the report. */
int main(int argc, char **argv)
{
    static const char *const log_opts[SOAK_INPUT_COUNT] = {
        "--recorder-log", "--hub-log", "--light-log", "--soil-log"
    };
    const char *program = argc > 0 ? argv[0] : "plant-soak-report";
    const char *logs[SOAK_INPUT_COUNT] = { NULL, NULL, NULL, NULL };
    const char *stores[STORE_MAX];
    size_t n_stores = 0;
    uint64_t light_ns = SOAK_REPORT_DEFAULT_LIGHT_NS;
    uint64_t soil_ns = SOAK_REPORT_DEFAULT_SOIL_NS;
    soak_report *r = NULL;
    int status = 0;
    int err;
    int i;
    size_t k;

    for (i = 1; i < argc; i += 2) {     /* every option takes a value */
        const char *opt = argv[i];
        const char *val = i + 1 < argc ? argv[i + 1] : NULL;
        int known = 0;

        if (strcmp(opt, "--help") == 0) {
            usage(stdout, program);
            return 0;
        }
        if (val == NULL || val[0] == '\0') {
            fprintf(stderr, "%s: %s needs a value\n", program, opt);
            usage(stderr, program);
            return 2;
        }
        for (k = 0; k < SOAK_INPUT_COUNT; k++) {
            if (strcmp(opt, log_opts[k]) == 0) {
                if (logs[k] != NULL) {
                    fprintf(stderr, "%s: %s given twice\n", program, opt);
                    return 2;
                }
                logs[k] = val;
                known = 1;
            }
        }
        if (strcmp(opt, "--store") == 0) {
            if (n_stores == STORE_MAX) {
                fprintf(stderr, "%s: more than %d --store files\n", program,
                        STORE_MAX);
                return 2;
            }
            stores[n_stores++] = val;
            known = 1;
        } else if (strcmp(opt, "--light-interval-s") == 0 ||
                   strcmp(opt, "--soil-interval-s") == 0) {
            if (!parse_interval_s(val, opt[2] == 'l' ? &light_ns
                                                     : &soil_ns)) {
                fprintf(stderr, "%s: %s must be 1 to %llu seconds\n",
                        program, opt, (unsigned long long)INTERVAL_S_MAX);
                return 2;
            }
            known = 1;
        }
        if (!known) {
            fprintf(stderr, "%s: unknown option '%s'\n", program, opt);
            usage(stderr, program);
            return 2;
        }
    }
    if (n_stores == 0 && logs[0] == NULL && logs[1] == NULL &&
        logs[2] == NULL && logs[3] == NULL) {
        fprintf(stderr, "%s: give at least one input\n", program);
        usage(stderr, program);
        return 2;
    }

    r = soak_report_create(light_ns, soil_ns);
    if (r == NULL) {
        fprintf(stderr, "%s: creating the report failed: %s\n", program,
                strerror(errno));
        return 1;
    }
    for (k = 0; k < SOAK_INPUT_COUNT; k++) {
        if (logs[k] == NULL) {
            continue;
        }
        err = soak_report_read_log(r, (soak_report_input)k, logs[k]);
        if (err == ENOMEM) {
            fprintf(stderr, "%s: out of memory reading '%s'\n", program,
                    logs[k]);
            status = 1;
            goto cleanup;
        }
        if (err != 0) {
            fprintf(stderr, "%s: reading '%s' failed: %s\n", program,
                    logs[k], strerror(err));
        }
    }
    for (k = 0; k < n_stores; k++) {
        err = soak_report_read_store(r, stores[k]);
        if (err == ENOMEM) {
            fprintf(stderr, "%s: out of memory reading '%s'\n", program,
                    stores[k]);
            status = 1;
            goto cleanup;
        }
        if (err != 0) {
            fprintf(stderr, "%s: reading '%s' failed: %s\n", program,
                    stores[k], strerror(err));
        }
    }
    err = soak_report_write(r, stdout);
    if (err != 0) {
        fprintf(stderr, "%s: writing the report failed: %s\n", program,
                strerror(err));
        status = 1;
        goto cleanup;
    }
    if (soak_report_input_failed(r)) {
        status = 1;
    }

cleanup:
    soak_report_destroy(r);
    if (fclose(stdout) != 0 && status == 0) {
        fprintf(stderr, "%s: closing stdout failed: %s\n", program,
                strerror(errno));
        status = 1;
    }
    return status;
}
