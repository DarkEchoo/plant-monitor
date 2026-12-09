/*
 * src/soak/recorder_args.c: plant-soak-recorder argument parsing and usage.
 * Touches no file: it rejects RAM-backed output folders (/tmp, /dev/shm) by
 * their path. Arguments: soak/recorder_args.h.
 */

#include "soak/recorder_args.h"

#include <string.h>

#define INTERVAL_MAX_S 3600UL
#define SAMPLES_MAX 10000000UL
#define NS_PER_S UINT64_C(1000000000)

/*
 * parse_decimal: digits only (no sign or space), 1 to max. strtoul alone
 * would accept " 1", "+1" and "-1".
 */
static int parse_decimal(const char *text, unsigned long max,
                         unsigned long *out)
{
    unsigned long v = 0;
    const char *p;

    if (*text == '\0') {
        return 0;
    }
    for (p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return 0;
        }
        v = v * 10 + (unsigned long)(*p - '0');
        if (v > max) {
            return 0;
        }
    }
    if (v == 0) {
        return 0;
    }
    *out = v;
    return 1;
}

/* under: path is dir or inside it ("/tmpx" is not under "/tmp"). */
static int under(const char *path, const char *dir)
{
    size_t n = strlen(dir);

    return strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

/* soak_path_is_ram: see recorder_args.h. */
int soak_path_is_ram(const char *path)
{
    return under(path, "/tmp") || under(path, "/dev/shm");
}

/* plain_path: no space or control character (it goes into key=value). */
static int plain_path(const char *p)
{
    for (; *p != '\0'; p++) {
        if ((unsigned char)*p <= ' ' || *p == 0x7f) {
            return 0;
        }
    }
    return 1;
}

/* take_value: the value after an option, refusing a repeat. */
static int take_value(int argc, char **argv, int *i, const char **slot,
                      FILE *err)
{
    if (*slot != NULL) {
        fprintf(err, "%s given twice\n", argv[*i]);
        return 0;
    }
    if (*i + 1 >= argc) {
        fprintf(err, "%s needs a value\n", argv[*i]);
        return 0;
    }
    *slot = argv[++*i];
    if (strcmp(argv[*i - 1], "--interval-s") != 0 &&
        strcmp(argv[*i - 1], "--samples") != 0 && !plain_path(*slot)) {
        fprintf(err, "%s may not contain spaces or control characters\n",
                argv[*i - 1]);
        return 0;
    }
    return 1;
}

/* take_flag: a flag that may appear once. */
static int take_flag(const char *opt, int *flag, FILE *err)
{
    if (*flag) {
        fprintf(err, "%s given twice\n", opt);
        return 0;
    }
    *flag = 1;
    return 1;
}

/* soak_parse_args: see recorder_args.h. */
soak_args_result soak_parse_args(int argc, char **argv, soak_options *opt,
                                 FILE *err)
{
    const char *interval = NULL;
    const char *samples = NULL;
    const char *proc_root = NULL;
    unsigned long v;
    int i;

    memset(opt, 0, sizeof *opt);
    opt->cfg.expect[SOAK_ROLE_HUB] = 1;
    opt->cfg.expect[SOAK_ROLE_LIGHT] = 1;
    opt->cfg.expect[SOAK_ROLE_SOIL] = 1;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int ok;

        if (strcmp(a, "--help") == 0) {
            return SOAK_ARGS_HELP;
        } else if (strcmp(a, "--out-dir") == 0) {
            ok = take_value(argc, argv, &i, &opt->out_dir, err);
        } else if (strcmp(a, "--interval-s") == 0) {
            ok = take_value(argc, argv, &i, &interval, err);
        } else if (strcmp(a, "--samples") == 0) {
            ok = take_value(argc, argv, &i, &samples, err);
        } else if (strcmp(a, "--hub-log") == 0) {
            ok = take_value(argc, argv, &i,
                            &opt->cfg.log_path[SOAK_SOURCE_HUB], err);
        } else if (strcmp(a, "--light-log") == 0) {
            ok = take_value(argc, argv, &i,
                            &opt->cfg.log_path[SOAK_SOURCE_LIGHT], err);
        } else if (strcmp(a, "--soil-log") == 0) {
            ok = take_value(argc, argv, &i,
                            &opt->cfg.log_path[SOAK_SOURCE_SOIL], err);
        } else if (strcmp(a, "--proc-root") == 0) {
            ok = take_value(argc, argv, &i, &proc_root, err);
        } else if (strcmp(a, "--expect-supervisor") == 0) {
            ok = take_flag(a, &opt->cfg.expect[SOAK_ROLE_SUPERVISOR], err);
        } else if (strcmp(a, "--simulated") == 0) {
            ok = take_flag(a, &opt->cfg.simulated, err);
        } else {
            fprintf(err, "unknown option: %s\n", a);
            ok = 0;
        }
        if (!ok) {
            return SOAK_ARGS_ERROR;
        }
    }
    if (opt->out_dir == NULL || opt->out_dir[0] == '\0') {
        fprintf(err, "--out-dir DIR is required\n");
        return SOAK_ARGS_ERROR;
    }
    if (soak_path_is_ram(opt->out_dir)) {
        fprintf(err, "--out-dir must not be under /tmp or /dev/shm (RAM, "
                     "lost at reboot); use a folder under your home\n");
        return SOAK_ARGS_ERROR;
    }
    opt->cfg.interval_ns = SOAK_DEFAULT_INTERVAL_NS;
    if (interval != NULL) {
        if (!parse_decimal(interval, INTERVAL_MAX_S, &v)) {
            fprintf(err, "--interval-s must be 1 to %lu\n", INTERVAL_MAX_S);
            return SOAK_ARGS_ERROR;
        }
        opt->cfg.interval_ns = (uint64_t)v * NS_PER_S;
    }
    if (samples != NULL) {
        if (!parse_decimal(samples, SAMPLES_MAX, &v)) {
            fprintf(err, "--samples must be 1 to %lu\n", SAMPLES_MAX);
            return SOAK_ARGS_ERROR;
        }
        opt->cfg.max_samples = v;
    }
    opt->cfg.proc_root = proc_root != NULL ? proc_root : "/proc";
    return SOAK_ARGS_RUN;
}

/* soak_usage: see recorder_args.h. */
void soak_usage(FILE *out, const char *program)
{
    fprintf(out,
            "Usage: %s --out-dir DIR [options]\n"
            "Record process liveness, CPU, memory, open files and cumulative\n"
            "event counts for the 48-hour soak (docs/design.md). It only\n"
            "observes: it never signals or restarts anything.\n"
            "\n"
            "  --out-dir DIR        new folder for recorder.log (created; not\n"
            "                       under /tmp or /dev/shm)\n"
            "  --interval-s N       seconds between samples, 1 to %lu\n"
            "                       (default 60)\n"
            "  --samples N          stop after N samples (default: until\n"
            "                       SIGTERM or SIGINT)\n"
            "  --hub-log PATH       hub text log to count events from\n"
            "  --light-log PATH     light capture text log\n"
            "  --soil-log PATH      soil capture text log\n"
            "  --expect-supervisor  report a missing plant-supervisor\n"
            "  --simulated          label every line SIMULATED\n"
            "  --proc-root DIR      /proc location (default /proc)\n"
            "  --help\n"
            "\n"
            "Exit status: 0 after a clean stop, 1 on failure, 2 on a usage\n"
            "error.\n", program, INTERVAL_MAX_S);
}
