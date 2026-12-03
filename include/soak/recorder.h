#ifndef SOAK_RECORDER_H
#define SOAK_RECORDER_H

#include "soak/event_tail.h"
#include "soak/proc_sample.h"

#include <stdint.h>
#include <stdio.h>

/*
 * The 48-hour soak recorder (docs/design.md, "48-hour test records"). It
 * only observes: it never signals, restarts or talks to the processes.
 *
 * Every interval (60 s by default, the first at startup) it:
 * - finds the hub, both capture processes and (if expected) the
 *   supervisor in /proc, and for each logs the PID and start time (which
 *   together identify a process, since PIDs are reused), state, CPU time
 *   and the CPU share since the last sample, VmRSS, VmHWM and open files;
 * - reports missing, duplicate and restarted processes;
 * - reads the new bytes of each program's text log and logs cumulative
 *   event counts (soak/event_tail.h).
 *
 * Each line is "<DATA> proc=recorder event=<e> mono_ns=<ns> ...", where
 * DATA is SIMULATED when --simulated was given or any followed log had a
 * SIMULATED line, LIVE when followed logs had only LIVE lines, and UNKNOWN
 * before any labeled line was read. A value that cannot be read is logged
 * as "<key>=none <key>_errno=<errno>", never as 0. The sample line is the
 * recorder's heartbeat.
 */

#define SOAK_DEFAULT_INTERVAL_NS UINT64_C(60000000000)   /* 60 s */
#define SOAK_PER_ROLE_MAX 4          /* instances of one role sampled */
#define SOAK_BOOT_ID_CAP 64

typedef struct soak_sys soak_sys;    /* src/soak/recorder_sys.h */

typedef struct soak_config {
    const char *proc_root;                     /* normally "/proc" */
    soak_programs programs;                    /* NULL names: defaults */
    const char *log_path[SOAK_SOURCE_COUNT];   /* NULL: not followed */
    int expect[SOAK_ROLE_COUNT];               /* nonzero: report missing */
    int simulated;                             /* label everything SIMULATED */
    long ticks_per_s;                          /* sysconf(_SC_CLK_TCK) */
    uint64_t interval_ns;
    uint64_t max_samples;                      /* 0: until stopped */
} soak_config;

/* What the recorder remembers about one role between samples. */
typedef struct soak_track {
    int known;                   /* an instance has been seen */
    long pid;
    uint64_t start_ticks;
    int cpu_known;               /* cpu_ticks and cpu_mono_ns are set */
    uint64_t cpu_ticks;
    uint64_t cpu_mono_ns;
    uint64_t restarts;           /* instance changes seen */
    uint64_t missing_samples;    /* samples without it since last seen */
} soak_track;

typedef struct soak_recorder {
    soak_config cfg;
    const soak_sys *sys;
    FILE *out;
    soak_track track[SOAK_ROLE_COUNT];
    soak_tail tail[SOAK_SOURCE_COUNT];
    char boot_id[SOAK_BOOT_ID_CAP];
    int boot_errno;
    uint64_t now_ns;             /* CLOCK_MONOTONIC for this sample */
    int now_errno;
    uint64_t samples;
    uint64_t late_wakeups;
    uint64_t missed_samples;
    int out_failed;              /* a write to out failed (sticky) */
    /* Each followed log's file identity, to notice a replaced file. */
    int log_id_known[SOAK_SOURCE_COUNT];
    uint64_t log_dev[SOAK_SOURCE_COUNT];
    uint64_t log_ino[SOAK_SOURCE_COUNT];
} soak_recorder;

/* Why soak_run ended. */
typedef enum soak_stop_reason {
    SOAK_STOP_SIGNAL,            /* SIGTERM or SIGINT */
    SOAK_STOP_SAMPLES,           /* max_samples reached */
    SOAK_STOP_ERROR              /* the text log or the wait failed */
} soak_stop_reason;

/*
 * soak_begin: set up r and log the start line (pid, boot ID, both clocks,
 * the settings). Returns 0, or EIO if the line could not be written.
 */
int soak_begin(soak_recorder *r, const soak_config *cfg, FILE *out,
               const soak_sys *sys);

/*
 * soak_sample: one sample (processes, then logs). final marks the sample
 * taken at stop. Returns 0, or EIO once a write to out has failed.
 */
int soak_sample(soak_recorder *r, int final);

/* soak_end: log the stop line (reason, both clocks, boot ID check).
 * Returns 0, or EIO if any write to out failed. */
int soak_end(soak_recorder *r, soak_stop_reason reason);

/*
 * soak_run: begin, sample now and then every interval until a stop
 * request or max_samples, take a final sample after a stop request, and
 * end. Returns 0 after a clean stop or EIO/the wait's errno on failure.
 * Uses sys->wait_until, so the caller must have set up the stop signals
 * (soak_block_stop_signals for the real table).
 */
int soak_run(soak_recorder *r, const soak_config *cfg, FILE *out,
             const soak_sys *sys);

/* soak_stop_reason_name: "signal", "samples" or "error". */
const char *soak_stop_reason_name(soak_stop_reason reason);

#endif
