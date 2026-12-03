#ifndef SUPERVISOR_SUPERVISOR_H
#define SUPERVISOR_SUPERVISOR_H

#include <stdint.h>
#include <stdio.h>

/*
 * Supervisor policy: the parts of plant-supervisor that make no system
 * calls, so they can be tested with plain numbers. The process side
 * (fork, exec, waitpid, signals, the lock and the state marker) is in
 * supervisor/supervisor_linux.h. See "Architecture" and the failure-mode
 * table in docs/design.md (mechanism E).
 *
 * What it detects: a child that EXITS or is KILLED by a signal (waitpid),
 * and, for a child started with ":hb=ROLE", a child that stays alive but
 * sends no valid heartbeat in time (ipc/heartbeat.h, contract v1,
 * agreed by Michael on PR #32, 2026-12-03). A child without ":hb" is
 * only known to be "still running", never "still working": a stuck one
 * is not detected.
 *
 * Exit-status contract of the supervised programs, checked against their
 * code (plant-capture on main 0082caa; plant-hub in PR #24 at 97f38e5):
 *   0  clean stop after SIGTERM/SIGINT (or --help);
 *   1  any runtime failure;
 *   2  a configuration error only: bad arguments, or (plant-capture) a
 *      capture_run config/env/sink check that fails the same way on every
 *      start.
 * Exit 2 is therefore the only exit status treated as permanent. Any
 * program added to the supervisor must keep this contract.
 */

#define SUPERVISOR_MAX_CHILDREN 8
#define SUPERVISOR_MAX_ARGS 32          /* per child, program included */
#define SUPERVISOR_NAME_MAX 16          /* characters, without the NUL */
#define SUPERVISOR_CONFIG_EXIT_STATUS 2

/* Production timings (proposed by Jesse 2026-12-02; the restart backoff
 * was agreed by Michael on PR #32, 2026-12-03, and stays provisional until the
 * soak). Tests pass shorter ones through supervisor_timing. */
#define SUPERVISOR_BACKOFF_BASE_NS  UINT64_C(1000000000)    /* 1 s */
#define SUPERVISOR_BACKOFF_CAP_NS   UINT64_C(60000000000)   /* 60 s */
#define SUPERVISOR_RESET_AFTER_NS   UINT64_C(300000000000)  /* 300 s */
#define SUPERVISOR_HEARTBEAT_NS     UINT64_C(10000000000)   /* 10 s */
/* design "Text logs and stopping" (capture) and "Planned shutdown" (hub) */
#define SUPERVISOR_STOP_FIRST_NS    UINT64_C(15000000000)   /* 15 s */
#define SUPERVISOR_STOP_LAST_NS     UINT64_C(10000000000)   /* 10 s */
/* Heartbeat deadlines for ":hb" children (contract v1, agreed): the
 * first valid heartbeat within 60 s of the start (it covers the hub's
 * recovery scan), then each within 30 s of the last valid one. */
#define SUPERVISOR_HB_FIRST_NS      UINT64_C(60000000000)   /* 60 s */
#define SUPERVISOR_HB_TIMEOUT_NS    UINT64_C(30000000000)   /* 30 s */
/* The write end of the heartbeat pipe in a ":hb" child, which also gets
 * "--heartbeat-fd 3" appended to its arguments. */
#define SUPERVISOR_HEARTBEAT_FD     3
/* Restartable failures in a row after which a child is logged as
 * degraded (child_degraded); a run of reset_after_ns clears it. */
#define SUPERVISOR_DEGRADED_FAILURES 3u

typedef struct {
    uint64_t backoff_base_ns;  /* delay after the first failure in a row */
    uint64_t backoff_cap_ns;   /* the delay never exceeds this */
    uint64_t reset_after_ns;   /* a run this long resets the count */
    uint64_t heartbeat_ns;     /* the supervisor's own heartbeat line */
    uint64_t stop_first_ns;    /* SIGTERM to SIGKILL, children stopped first */
    uint64_t stop_last_ns;     /* SIGTERM to SIGKILL, ":last" children */
    uint64_t hb_first_ns;      /* ":hb": start to the first heartbeat */
    uint64_t hb_timeout_ns;    /* ":hb": the longest gap between them */
} supervisor_timing;

/* supervisor_default_timing: the production values above. */
void supervisor_default_timing(supervisor_timing *t);

typedef struct {
    char name[SUPERVISOR_NAME_MAX + 1];
    int stop_last;                       /* ":last": stopped after others */
    int restart_once;                    /* ":once": never restarted */
    unsigned heartbeat_process;          /* ":hb=ROLE": 1 light, 2 soil,
                                            3 hub; 0 = no heartbeat */
    int argc;                            /* program and its arguments,
                                            "--heartbeat-fd 3" included */
    char *argv[SUPERVISOR_MAX_ARGS + 1]; /* NULL-terminated, for execv */
} supervisor_child_spec;

typedef struct {
    const char *run_dir;   /* lock, state marker and child logs */
    int simulated;         /* label every supervisor line SIMULATED */
    int child_count;
    supervisor_child_spec children[SUPERVISOR_MAX_CHILDREN];
} supervisor_options;

typedef enum {
    SUPERVISOR_ARGS_RUN = 0,
    SUPERVISOR_ARGS_HELP,
    SUPERVISOR_ARGS_ERROR   /* the reason was written to err */
} supervisor_args_result;

/*
 * supervisor_parse_args:
 *   --run-dir DIR [--simulated]
 *       -- NAME[:last][:once][:hb=ROLE] PROGRAM [ARG...] [-- ...]...
 * or --help. Every "--" starts a child, so no child argument may be "--".
 * NAME is 1-16 of [a-z0-9_-] and unique; it names the child's log file.
 * ":last" stops the child after the others (the hub). ":once" starts it
 * but never restarts it automatically. Storage recovery (#27) is merged:
 * a restarted plant-hub reopens its own log, and refuses a damaged one
 * (exit 1, file untouched), which is then retried with backoff (agreed on
 * #32). Run the hub as "hub:last:once" until a hub restart under the
 * supervisor has been checked on the Pi; drop ":once" before the soak.
 * ":hb=ROLE" (light, soil or hub) gives the child a heartbeat pipe on fd
 * 3 and appends "--heartbeat-fd 3" to its arguments, so with it a child
 * may have at most SUPERVISOR_MAX_ARGS - 2 arguments of its own. Each
 * suffix may appear once, in any order.
 * PROGRAM is run with execv: no PATH search. The argv strings are not
 * copied, so argv must outlive opt.
 */
supervisor_args_result supervisor_parse_args(int argc, char **argv,
                                             supervisor_options *opt,
                                             FILE *err);

/* supervisor_usage: the --help text. */
void supervisor_usage(FILE *out, const char *program);

/* How one child run ended. */
typedef enum {
    SUPERVISOR_END_STOPPED = 0,       /* ended after the supervisor asked */
    SUPERVISOR_END_KILLED_AFTER_TIMEOUT, /* SIGKILL from the supervisor */
    SUPERVISOR_END_EXITED_UNEXPECTEDLY,  /* status 0, nobody asked */
    SUPERVISOR_END_FAILED,               /* nonzero status other than 2 */
    SUPERVISOR_END_CONFIG_ERROR,         /* status 2: never restarted */
    SUPERVISOR_END_CRASHED,              /* killed by a signal */
    SUPERVISOR_END_START_FAILED,         /* fork/setup/exec failed, retry */
    SUPERVISOR_END_START_CONFIG_ERROR,   /* exec found no usable program */
    SUPERVISOR_END_HUNG                  /* no valid heartbeat in time;
                                            stopped by the supervisor */
} supervisor_end;

/*
 * supervisor_classify: classify a waitpid status. stop_requested: the
 * supervisor had sent SIGTERM to this child (or was stopping). killed:
 * the supervisor had sent it SIGKILL. Once a stop was requested, every
 * ending is STOPPED (or KILLED_AFTER_TIMEOUT); the caller logs the raw
 * status as well, so a failed stop is still visible.
 */
supervisor_end supervisor_classify(int wait_status, int stop_requested,
                                   int killed);

/* supervisor_end_name: the log name of an ending. */
const char *supervisor_end_name(supervisor_end end);

/* supervisor_should_restart: 1 unless the ending is a stop, a timeout
 * kill during a stop, or a configuration error. */
int supervisor_should_restart(supervisor_end end);

/*
 * supervisor_exec_errno_is_config: 1 if execv failing with err LOOKS like
 * a configuration error (no such file, not executable, not a valid
 * executable, a bad path). Every other errno (for example ENOMEM, EAGAIN,
 * EMFILE, ETXTBSY) is recoverable.
 */
int supervisor_exec_errno_is_config(int err);

/*
 * supervisor_start_error_is_permanent: 1 only if err looks like a
 * configuration error AND this child's program has never been exec'd
 * successfully by this supervisor. Once it has run, the same errno more
 * likely means the binary is being rebuilt or replaced (a relink passes
 * through ENOENT, EACCES and ENOEXEC), so it is retried with backoff and
 * never abandoned.
 */
int supervisor_start_error_is_permanent(int err, int ever_started);

/*
 * supervisor_failures_after: the number of failures in a row after a run
 * of runtime_ns ended in a restartable way. A run of at least
 * reset_after_ns resets the count first, so the next delay is the base
 * again. Saturates instead of wrapping.
 */
unsigned supervisor_failures_after(const supervisor_timing *t,
                                   unsigned failures_before,
                                   uint64_t runtime_ns);

/*
 * supervisor_backoff_ns: the delay before restart number `failures` in
 * a row (1 = first failure): base * 2^(failures-1), never above the cap
 * and never 0 for failures >= 1. Returns 0 for failures == 0.
 */
uint64_t supervisor_backoff_ns(const supervisor_timing *t, unsigned failures);

#endif
