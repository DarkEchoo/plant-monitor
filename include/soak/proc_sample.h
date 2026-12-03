#ifndef SOAK_PROC_SAMPLE_H
#define SOAK_PROC_SAMPLE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Pure parsers for the Linux /proc text the soak recorder reads (see
 * proc(5)). Nothing here opens a file: soak/recorder.h reads the bytes and
 * passes them in, so every parser is tested with plain strings.
 */

/* The program names the recorder looks for (argv[0] without its folder).
 * The supervisor does not exist yet; its name is the proposed one. */
#define SOAK_HUB_PROGRAM "plant-hub"
#define SOAK_CAPTURE_PROGRAM "plant-capture"
#define SOAK_SUPERVISOR_PROGRAM "plant-supervisor"

/* The names to look for. The real recorder uses soak_default_programs;
 * the Linux test uses its own names, so a test run and a real soak on the
 * same machine never see each other's processes. */
typedef struct soak_programs {
    const char *hub;
    const char *capture;
    const char *supervisor;
} soak_programs;

extern const soak_programs soak_default_programs;

/* The processes of a soak run. */
typedef enum soak_role {
    SOAK_ROLE_NONE = -1,
    SOAK_ROLE_HUB = 0,
    SOAK_ROLE_LIGHT,        /* plant-capture --sensor light */
    SOAK_ROLE_SOIL,         /* plant-capture --sensor soil */
    SOAK_ROLE_SUPERVISOR,
    SOAK_ROLE_COUNT
} soak_role;

/* The fields of /proc/PID/stat the recorder uses. */
typedef struct soak_proc_stat {
    char state;                 /* field 3: R, S, D, Z, T, t, ... */
    uint64_t utime_ticks;       /* field 14, in clock ticks */
    uint64_t stime_ticks;       /* field 15, in clock ticks */
    uint64_t start_ticks;       /* field 22: start time after boot */
    char comm[16];              /* field 2 without its parentheses */
} soak_proc_stat;

/*
 * soak_parse_stat: one /proc/PID/stat line (len bytes, no NUL needed).
 * The name in field 2 may hold spaces and ')', so the fields after it are
 * found from the last ')'. Returns 0, or EINVAL for anything that is not a
 * whole stat line; *out is then unspecified.
 */
int soak_parse_stat(const char *text, size_t len, soak_proc_stat *out);

/*
 * soak_parse_status_kb: the value of the "<key>:   N kB" line of
 * /proc/PID/status, in kB. Returns 0, ENOENT when no line has that key
 * (a zombie has no VmRSS), or EINVAL when the line is malformed.
 */
int soak_parse_status_kb(const char *text, size_t len, const char *key,
                         uint64_t *out_kb);

/*
 * soak_classify_cmdline: the role of a process from /proc/PID/cmdline
 * (NUL-separated arguments, possibly cut short). plant-capture needs
 * "--sensor light" or "--sensor soil" as two arguments, as capture_args
 * parses them. Anything else, including an empty cmdline, is NONE.
 */
soak_role soak_classify_cmdline(const char *cmdline, size_t len,
                                const soak_programs *programs);

/*
 * soak_comm_is_ours: nonzero when a stat name (comm, which the kernel cuts
 * to 15 bytes) is one of our programs. Used for processes with an empty
 * cmdline, such as zombies, whose role cannot be told.
 */
int soak_comm_is_ours(const char *comm, const soak_programs *programs);

/* soak_role_name: "hub", "light", "soil", "supervisor" or "none". */
const char *soak_role_name(soak_role role);

#endif
