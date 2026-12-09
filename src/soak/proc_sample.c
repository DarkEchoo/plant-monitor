/*
 * src/soak/proc_sample.c: Parsers for /proc/PID/stat, /proc/PID/status and
 * cmdline text, and the classification of a process as one of ours by name.
 * Pure: the recorder reads the files. Field positions follow proc(5).
 */

#include "soak/proc_sample.h"

#include <errno.h>
#include <string.h>

const soak_programs soak_default_programs = {
    SOAK_HUB_PROGRAM, SOAK_CAPTURE_PROGRAM, SOAK_SUPERVISOR_PROGRAM
};

/* Fields of /proc/PID/stat, counted from 1 as proc(5) does. */
#define STAT_FIELD_STATE 3
#define STAT_FIELD_UTIME 14
#define STAT_FIELD_STIME 15
#define STAT_FIELD_START 22

/*
 * parse_u64: the decimal digits in [p, end) as a uint64_t. Digits only:
 * no sign, no space, no overflow. Returns 0 or EINVAL.
 */
static int parse_u64(const char *p, const char *end, uint64_t *out)
{
    uint64_t v = 0;

    if (p >= end) {
        return EINVAL;
    }
    for (; p < end; p++) {
        unsigned d;

        if (*p < '0' || *p > '9') {
            return EINVAL;
        }
        d = (unsigned)(*p - '0');
        if (v > (UINT64_MAX - d) / 10) {
            return EINVAL;
        }
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

/* soak_parse_stat: see proc_sample.h. */
int soak_parse_stat(const char *text, size_t len, soak_proc_stat *out)
{
    const char *end = text + len;
    const char *open = memchr(text, '(', len);
    const char *close = NULL;
    const char *p;
    size_t comm_len;
    int field = STAT_FIELD_STATE;

    if (open == NULL) {
        return EINVAL;
    }
    for (p = open; p < end; p++) {          /* the last ')' */
        if (*p == ')') {
            close = p;
        }
    }
    if (close == NULL || end - close < 3 || close[1] != ' ') {
        return EINVAL;
    }
    comm_len = (size_t)(close - open - 1);
    if (comm_len >= sizeof out->comm) {
        comm_len = sizeof out->comm - 1;
    }
    memcpy(out->comm, open + 1, comm_len);
    out->comm[comm_len] = '\0';

    p = close + 2;
    while (field <= STAT_FIELD_START) {
        const char *f = p;
        int rc = 0;

        while (p < end && *p != ' ' && *p != '\n') {
            p++;
        }
        if (p == f) {
            return EINVAL;               /* missing or empty field */
        }
        switch (field) {
        case STAT_FIELD_STATE:
            if (p - f != 1) {
                return EINVAL;
            }
            out->state = *f;
            break;
        case STAT_FIELD_UTIME:
            rc = parse_u64(f, p, &out->utime_ticks);
            break;
        case STAT_FIELD_STIME:
            rc = parse_u64(f, p, &out->stime_ticks);
            break;
        case STAT_FIELD_START:
            rc = parse_u64(f, p, &out->start_ticks);
            break;
        default:
            break;
        }
        if (rc != 0) {
            return rc;
        }
        if (field < STAT_FIELD_START) {
            if (p >= end || *p != ' ') {
                return EINVAL;           /* cut short */
            }
            p++;
        }
        field++;
    }
    return 0;
}

/* soak_parse_status_kb: see proc_sample.h. */
int soak_parse_status_kb(const char *text, size_t len, const char *key,
                         uint64_t *out_kb)
{
    const char *end = text + len;
    const char *line = text;
    size_t key_len = strlen(key);

    while (line < end) {
        const char *nl = memchr(line, '\n', (size_t)(end - line));
        const char *line_end = nl != NULL ? nl : end;

        if ((size_t)(line_end - line) > key_len &&
            memcmp(line, key, key_len) == 0 && line[key_len] == ':') {
            const char *p = line + key_len + 1;
            const char *digits;

            while (p < line_end && (*p == ' ' || *p == '\t')) {
                p++;
            }
            digits = p;
            while (p < line_end && *p >= '0' && *p <= '9') {
                p++;
            }
            if (line_end - p != 3 || memcmp(p, " kB", 3) != 0) {
                return EINVAL;
            }
            return parse_u64(digits, p, out_kb);
        }
        line = line_end + 1;
    }
    return ENOENT;
}

/* base_name: the part of an argument after its last '/'. */
static const char *base_name(const char *arg)
{
    const char *slash = strrchr(arg, '/');

    return slash != NULL ? slash + 1 : arg;
}

/* soak_classify_cmdline: see proc_sample.h. */
soak_role soak_classify_cmdline(const char *cmdline, size_t len,
                                const soak_programs *programs)
{
    const char *end = cmdline + len;
    const char *arg = cmdline;
    const char *argv0;
    const char *name;
    int want_sensor = 0;

    if (len == 0 || memchr(cmdline, '\0', len) == NULL) {
        return SOAK_ROLE_NONE;   /* empty, or argv[0] alone and unended */
    }
    argv0 = cmdline;
    name = base_name(argv0);
    if (strcmp(name, programs->hub) == 0) {
        return SOAK_ROLE_HUB;
    }
    if (strcmp(name, programs->supervisor) == 0) {
        return SOAK_ROLE_SUPERVISOR;
    }
    if (strcmp(name, programs->capture) != 0) {
        return SOAK_ROLE_NONE;
    }
    /* Walk the later arguments; the last may lack its NUL. */
    arg += strlen(arg) + 1;
    while (arg < end) {
        const char *nul = memchr(arg, '\0', (size_t)(end - arg));
        size_t n = nul != NULL ? (size_t)(nul - arg) : (size_t)(end - arg);

        if (want_sensor) {
            if (n == 5 && memcmp(arg, "light", 5) == 0) {
                return SOAK_ROLE_LIGHT;
            }
            if (n == 4 && memcmp(arg, "soil", 4) == 0) {
                return SOAK_ROLE_SOIL;
            }
            return SOAK_ROLE_NONE;
        }
        want_sensor = n == 8 && memcmp(arg, "--sensor", 8) == 0;
        arg += n + 1;
    }
    return SOAK_ROLE_NONE;
}

/* soak_comm_is_ours: see proc_sample.h. */
int soak_comm_is_ours(const char *comm, const soak_programs *programs)
{
    const char *const names[] = {
        programs->hub, programs->capture, programs->supervisor
    };
    size_t i;

    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        /* comm is cut to 15 bytes, so compare at most that much */
        if (comm[0] != '\0' && strncmp(comm, names[i], 15) == 0) {
            return 1;
        }
    }
    return 0;
}

/* soak_role_name: see proc_sample.h. */
const char *soak_role_name(soak_role role)
{
    switch (role) {
    case SOAK_ROLE_HUB: return "hub";
    case SOAK_ROLE_LIGHT: return "light";
    case SOAK_ROLE_SOIL: return "soil";
    case SOAK_ROLE_SUPERVISOR: return "supervisor";
    case SOAK_ROLE_NONE:
    case SOAK_ROLE_COUNT:
        break;
    }
    return "none";
}
