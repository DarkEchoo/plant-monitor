/*
 * src/supervisor/supervisor_linux.c: plant-supervisor process: takes
 * RUN_DIR/supervisor.lock (flock), forks and execs each child with its own
 * heartbeat pipe, and runs one single-threaded pselect loop: stop signals and
 * SIGCHLD are blocked except inside pselect, waitpid reaps children,
 * heartbeat bytes go through ipc/heartbeat.h, and the policy in supervisor.c
 * decides restarts. Children get PR_SET_PDEATHSIG so they stop if the
 * supervisor dies. The supervisor owns every child's pipe and closes it when
 * the child ends. Contract: supervisor/supervisor_linux.h.
 */

/* flock() is BSD, not POSIX: glibc declares it under _DEFAULT_SOURCE. */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "supervisor_linux_sys.h"
#include "ipc/heartbeat.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#if defined(__linux__) && defined(SYS_close_range) && \
    !defined(CLOSE_RANGE_CLOEXEC)
#define CLOSE_RANGE_CLOEXEC (1U << 2)   /* linux/close_range.h, 5.11+ */
#endif

/* The plant-supervisor process; see supervisor/supervisor_linux.h. */

#define BOOT_ID_PATH "/proc/sys/kernel/random/boot_id"
#define BOOT_ID_CAP 40
#define STATE_CAP 256
#define NS_PER_S UINT64_C(1000000000)
#define EMERGENCY_POLL_NS UINT64_C(50000000)   /* 50 ms */
#define CLOSE_LIMIT_CAP 65536L                  /* fds closed in a child */
#define HB_READ_CAP 256                         /* bytes per heartbeat read */
/* Heartbeat reads per loop pass for a running child (16 x 256 bytes =
 * 256 messages; a healthy child sends one per tick). A child that writes
 * faster than this cannot keep the loop from its stop, deadline and reap
 * checks: the rest is read on the next pass. */
#define HB_READS_PER_PASS 16u
/* Reads when draining the pipe of a child that has ended: four times a
 * default 64 KiB pipe (256 KiB). Past that (a descendant still writing to
 * the inherited end, or a child that enlarged its pipe), the rest is
 * discarded and heartbeat_drain_capped is logged once. */
#define HB_READS_FINAL 1024u
#define HB_MALFORMED_LOG_MAX 10u                /* logged per run; then counted */

/* Child start stages reported through the close-on-exec pipe. */
enum {
    STAGE_PARENT_DEATH = 1,
    STAGE_SIGMASK,
    STAGE_SIGPIPE,
    STAGE_DUP,
    STAGE_PROCESS_GROUP,
    STAGE_HEARTBEAT_FD,
    STAGE_EXEC
};

typedef enum {
    SLOT_WAITING = 0,   /* not running; restart_at_ns says when */
    SLOT_RUNNING,
    SLOT_GAVE_UP,       /* a configuration error: never restarted */
    SLOT_DONE           /* stopped by the supervisor */
} slot_state;

typedef struct {
    const supervisor_child_spec *spec;
    slot_state state;
    pid_t pid;
    int log_fd;
    unsigned failures;      /* restartable endings in a row */
    unsigned attempts;      /* starts tried, including failed ones */
    int ever_started;       /* its program was exec'd at least once */
    uint64_t started_ns;
    uint64_t restart_at_ns;
    int term_sent;
    int kill_sent;
    /* Heartbeats (":hb" children only; see ipc/heartbeat.h). */
    int hb_fd;                  /* read end of this run's pipe, or -1 */
    heartbeat_reader hb;
    uint64_t hb_deadline_ns;    /* hung if no valid heartbeat by then */
    uint64_t hb_valid;          /* counts for this run */
    uint64_t hb_malformed;
    uint64_t hb_partial;
    int hb_seen;                /* a valid heartbeat arrived this run */
    unsigned hb_state;          /* the last valid state */
    int hung;                   /* hang found; being stopped */
    uint64_t hung_kill_at_ns;   /* SIGKILL if still running then */
    int degraded;               /* child_degraded logged, not yet cleared */
} slot;

typedef struct {
    const supervisor_options *opt;
    const supervisor_timing *t;
    const supervisor_sys *sys;
    FILE *log;
    const char *label;
    pid_t pid;
    char boot_id[BOOT_ID_CAP];
    int dir_fd;
    int lock_fd;
    int null_fd;
    long close_limit;           /* close fds 3..close_limit-1 in children */
    slot slots[SUPERVISOR_MAX_CHILDREN];
    int stopping;
    int phase;                  /* 1: others, 2: :last, 3: all stopped */
    uint64_t phase_deadline_ns;
    uint64_t next_heartbeat_ns;
    unsigned long restarts;
    unsigned long hangs;        /* child_hung events */
    uint64_t hb_malformed_total; /* every malformed message, all runs */
    int hb_children;            /* children started with ":hb" */
    unsigned long log_failures;
    sigset_t orig_mask;
    sigset_t wait_mask;
    sigset_t child_mask;    /* orig_mask without SIGTERM */
    int mask_set;
    struct sigaction old_pipe;
    struct sigaction old_term;
    struct sigaction old_int;
    struct sigaction old_chld;
    struct sigaction old_hup;
    int hup_is_stop;            /* 0 when SIGHUP was ignored (nohup) */
    int handlers_set;
} sup;

static volatile sig_atomic_t g_stop_signal;

/* on_stop: remember the stop signal; the loop acts on it. */
static void on_stop(int signal_number)
{
    g_stop_signal = signal_number;
}

/* on_child: only interrupts pselect; waitpid finds the child. */
static void on_child(int signal_number)
{
    (void)signal_number;
}

/* real_set_parent_death_signal: PR_SET_PDEATHSIG where it exists. */
static int real_set_parent_death_signal(int signal_number)
{
#ifdef __linux__
    return prctl(PR_SET_PDEATHSIG, (unsigned long)signal_number, 0UL, 0UL,
                 0UL) == 0 ? 0 : -1;
#else
    (void)signal_number;
    errno = ENOSYS;
    return -1;
#endif
}

const supervisor_sys supervisor_real_sys = {
    real_set_parent_death_signal, getppid, NULL, NULL, pselect, read
};

/* supervisor_child_guard: see supervisor_linux_sys.h. */
int supervisor_child_guard(pid_t expected_parent, const supervisor_sys *sys)
{
    if (sys->before_parent_death != NULL) {
        sys->before_parent_death(sys->hook_ctx);
    }
    if (sys->set_parent_death_signal(SIGTERM) != 0 && errno != ENOSYS) {
        return -1;
    }
    return sys->getppid() != expected_parent ? 1 : 0;
}

/* add_sat: a + b, saturating at UINT64_MAX. */
static uint64_t add_sat(uint64_t a, uint64_t b)
{
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

/* mono_now: CLOCK_MONOTONIC in ns; 0, or the errno of the failed read. */
static int mono_now(uint64_t *ns)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return errno != 0 ? errno : EINVAL;
    }
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 ||
        (uint64_t)ts.tv_sec > (UINT64_MAX - (uint64_t)ts.tv_nsec) / NS_PER_S) {
        return ERANGE;
    }
    *ns = (uint64_t)ts.tv_sec * NS_PER_S + (uint64_t)ts.tv_nsec;
    return 0;
}

/* now_after: a fresh CLOCK_MONOTONIC reading taken AFTER the work just
 * done (signals sent, lines logged), so a delay or stop limit counts from
 * then and is never shortened by that work. If the read fails, fallback
 * (an earlier time) is used; the loop's next clock read then fails too
 * and stops the supervisor. */
static uint64_t now_after(uint64_t fallback)
{
    uint64_t ns;

    return mono_now(&ns) == 0 && ns >= fallback ? ns : fallback;
}

/* note_log_failure: count a failed text log write; tell stderr once. */
static void note_log_failure(sup *s, int err)
{
    if (s->log_failures == 0) {
        fprintf(stderr, "plant-supervisor: writing the text log failed: "
                        "%s; supervision continues, exit status will be "
                        "1\n", strerror(err != 0 ? err : EIO));
    }
    s->log_failures++;
}

/* logf_event: one text log line; see the format in supervisor_linux.h. */
static void logf_event(sup *s, const char *event, const char *fmt, ...)
{
    uint64_t ns = 0;
    int clock_err = mono_now(&ns);
    int bad = 0;
    int err = 0;
    va_list ap;

    errno = 0;
    if (fprintf(s->log, "%s process=supervisor event=%s ", s->label,
                event) < 0) {
        bad = 1;
        err = errno;
    }
    if (!bad && (clock_err == 0
                 ? fprintf(s->log, "mono_ns=%" PRIu64, ns)
                 : fprintf(s->log, "mono_ns=none")) < 0) {
        bad = 1;
        err = errno;
    }
    if (!bad && fmt != NULL) {
        va_start(ap, fmt);
        if (vfprintf(s->log, fmt, ap) < 0) {
            bad = 1;
            err = errno;
        }
        va_end(ap);
    }
    if (!bad && clock_err != 0 &&
        fprintf(s->log, " mono_errno=%d", clock_err) < 0) {
        bad = 1;
        err = errno;
    }
    if (!bad && (fputc('\n', s->log) == EOF || fflush(s->log) != 0)) {
        bad = 1;
        err = errno;
    }
    if (bad || ferror(s->log)) {
        clearerr(s->log);
        note_log_failure(s, err);
    }
}

/* log_errno: an event with op, errno and its text. */
static void log_errno(sup *s, const char *event, const char *op, int err)
{
    logf_event(s, event, " op=%s errno=%d errno_text=\"%s\"", op, err,
               strerror(err));
}

/* close_logged: close fd and log a failure; -1 is ignored. */
static void close_logged(sup *s, int fd, const char *what)
{
    if (fd >= 0 && close(fd) != 0) {
        logf_event(s, "close_failed", " what=%s errno=%d", what, errno);
    }
}

/* read_boot_id: the boot ID into s->boot_id ("none" on failure);
 * returns 0 or the errno. */
static int read_boot_id(sup *s)
{
    char buf[BOOT_ID_CAP];
    ssize_t n;
    int fd;
    int err = 0;
    size_t i;

    strcpy(s->boot_id, "none");
    fd = open(BOOT_ID_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return errno != 0 ? errno : EIO;
    }
    do {
        n = read(fd, buf, sizeof buf - 1);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        err = errno != 0 ? errno : EIO;
    }
    if (close(fd) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    if (err != 0) {
        return err;
    }
    buf[n] = '\0';
    if (n > 0 && buf[n - 1] == '\n') {
        buf[--n] = '\0';
    }
    if (n == 0) {
        return EINVAL;
    }
    for (i = 0; i < (size_t)n; i++) {
        if (!((buf[i] >= '0' && buf[i] <= '9') ||
              (buf[i] >= 'a' && buf[i] <= 'f') || buf[i] == '-')) {
            return EINVAL;
        }
    }
    memcpy(s->boot_id, buf, (size_t)n + 1);
    return 0;
}

/* read_previous: read the state marker and log previous_run. Only the
 * lock holder calls this. */
static void read_previous(sup *s)
{
    char buf[STATE_CAP];
    char state[16];
    char boot[BOOT_ID_CAP];
    long pid = 0;
    size_t used = 0;
    ssize_t n;
    int fd = openat(s->dir_fd, SUPERVISOR_STATE_NAME, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        if (errno == ENOENT) {
            logf_event(s, "previous_run", " state=none");
        } else {
            logf_event(s, "previous_run", " state=unknown op=open errno=%d",
                       errno);
        }
        return;
    }
    for (;;) {
        n = read(fd, buf + used, sizeof buf - 1 - used);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        if (used == sizeof buf - 1) {
            break;
        }
    }
    if (n < 0) {
        logf_event(s, "previous_run", " state=unknown op=read errno=%d",
                   errno);
        close_logged(s, fd, "state");
        return;
    }
    close_logged(s, fd, "state");
    buf[used] = '\0';

    if (used == 0 || buf[used - 1] != '\n' ||
        memchr(buf, '\n', used) != buf + used - 1 ||
        sscanf(buf, "state=%15s pid=%ld boot_id=%39s", state, &pid,
               boot) != 3 ||
        (strcmp(state, "running") != 0 && strcmp(state, "stopped") != 0)) {
        logf_event(s, "previous_run", " state=unknown reason=malformed");
        return;
    }
    if (strcmp(state, "stopped") == 0) {
        logf_event(s, "previous_run", " state=clean_stop previous_pid=%ld "
                   "previous_boot_id=%s", pid, boot);
        return;
    }
    logf_event(s, "previous_run", " state=unclean previous_pid=%ld "
               "previous_boot_id=%s same_boot=%s cause=unknown "
               "note=\"no clean stop recorded: crash, SIGKILL, failed exit, "
               "power loss or reboot\"", pid, boot,
               strcmp(boot, "none") == 0 || strcmp(s->boot_id, "none") == 0
               ? "unknown" : strcmp(boot, s->boot_id) == 0 ? "yes" : "no");
}

/* write_state: replace the marker atomically; 0 or the errno (logged). */
static int write_state(sup *s, const char *state)
{
    char line[STATE_CAP];
    const char *op = "open";
    int len;
    size_t done = 0;
    int fd;
    int err = 0;

    len = snprintf(line, sizeof line, "state=%s pid=%ld boot_id=%s\n",
                   state, (long)s->pid, s->boot_id);
    if (len < 0 || (size_t)len >= sizeof line) {
        logf_event(s, "state_write_failed", " state=%s op=format", state);
        return EOVERFLOW;
    }
    fd = openat(s->dir_fd, SUPERVISOR_STATE_TMP_NAME,
                O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        err = errno;
        goto fail;
    }
    op = "write";
    while (done < (size_t)len) {
        ssize_t n = write(fd, line + done, (size_t)len - done);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            err = n < 0 ? errno : EIO;
            goto fail;
        }
        done += (size_t)n;
    }
    op = "fsync";
    if (fsync(fd) != 0) {
        err = errno;
        goto fail;
    }
    op = "close";
    if (close(fd) != 0) {
        fd = -1;
        err = errno;
        goto fail;
    }
    fd = -1;
    op = "rename";
    if (renameat(s->dir_fd, SUPERVISOR_STATE_TMP_NAME, s->dir_fd,
                 SUPERVISOR_STATE_NAME) != 0) {
        err = errno;
        goto fail;
    }
    op = "fsync_dir";
    if (fsync(s->dir_fd) != 0) {
        err = errno;
        goto fail;
    }
    logf_event(s, "state_written", " state=%s", state);
    return 0;

fail:
    if (fd >= 0) {
        close_logged(s, fd, "state_tmp");
    }
    logf_event(s, "state_write_failed", " state=%s op=%s errno=%d "
               "errno_text=\"%s\"", state, op, err, strerror(err));
    return err != 0 ? err : EIO;
}

/* child_report: tell the supervisor which step failed, then exit.
 * Runs in the child after fork: async-signal-safe calls only. */
static void child_report(int fd, int stage, int err)
{
    int rep[2];
    ssize_t n;

    rep[0] = stage;
    rep[1] = err;
    n = write(fd, rep, sizeof rep);
    (void)n;
    _exit(SUPERVISOR_START_FAILED_EXIT_STATUS);
}

/* move_fd: make from appear as to, without close-on-exec. */
static int move_fd(int from, int to)
{
    int flags;

    if (from == to) {
        flags = fcntl(to, F_GETFD);
        return flags < 0 ? -1 : fcntl(to, F_SETFD, flags & ~FD_CLOEXEC);
    }
    while (dup2(from, to) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

/* child_exec: the child's steps from fork to execv; never returns. */
static void child_exec(const sup *s, const slot *c, int report_fd,
                       int hb_fd)
{
    struct sigaction dfl;
    int first_closed = STDERR_FILENO + 1;
    int fd;
    int guard = supervisor_child_guard(s->pid, s->sys);

    if (guard == 1) {
        _exit(SUPERVISOR_ORPHAN_EXIT_STATUS);
    }
    if (guard < 0) {
        child_report(report_fd, STAGE_PARENT_DEATH, errno);
    }
    /* Its own process group: a terminal Ctrl-C (or anything else that
     * signals the supervisor's whole group) reaches only the supervisor,
     * which then stops the children in order. The parent sets it too. */
    if (setpgid(0, 0) != 0) {
        child_report(report_fd, STAGE_PROCESS_GROUP, errno);
    }
    /* Default dispositions BEFORE the mask is restored. The child still
     * has the supervisor's handlers, which only set a flag: a SIGTERM
     * pending from the parent-death signal (the supervisor died after the
     * getppid check) or sent to the new group would otherwise be caught
     * and lost, and the program would start orphaned. With SIG_DFL it
     * ends the child as soon as the mask is restored, before execv.
     * SIGHUP goes back to what the supervisor inherited (ignored under
     * nohup), everything else to the default. */
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    if (sigemptyset(&dfl.sa_mask) != 0 ||
        sigaction(SIGPIPE, &dfl, NULL) != 0 ||
        sigaction(SIGTERM, &dfl, NULL) != 0 ||
        sigaction(SIGINT, &dfl, NULL) != 0 ||
        sigaction(SIGCHLD, &dfl, NULL) != 0 ||
        sigaction(SIGHUP, s->hup_is_stop ? &dfl : &s->old_hup, NULL) != 0) {
        child_report(report_fd, STAGE_SIGPIPE, errno);
    }
    if (sigprocmask(SIG_SETMASK, &s->child_mask, NULL) != 0) {
        child_report(report_fd, STAGE_SIGMASK, errno);
    }
    if (move_fd(s->null_fd, STDIN_FILENO) != 0 ||
        move_fd(c->log_fd, STDOUT_FILENO) != 0 ||
        move_fd(c->log_fd, STDERR_FILENO) != 0) {
        child_report(report_fd, STAGE_DUP, errno);
    }
    /* A ":hb" child gets the heartbeat pipe's write end as fd 3, without
     * close-on-exec (dup2 clears it; hb_fd is always above 3). If the
     * report pipe happens to be fd 3, it moves up first. */
    if (hb_fd >= 0) {
        if (report_fd == SUPERVISOR_HEARTBEAT_FD) {
            int moved = fcntl(report_fd, F_DUPFD_CLOEXEC,
                              SUPERVISOR_HEARTBEAT_FD + 1);

            if (moved < 0) {
                child_report(report_fd, STAGE_HEARTBEAT_FD, errno);
            }
            report_fd = moved;
        }
        if (move_fd(hb_fd, SUPERVISOR_HEARTBEAT_FD) != 0) {
            child_report(report_fd, STAGE_HEARTBEAT_FD, errno);
        }
        first_closed = SUPERVISOR_HEARTBEAT_FD + 1;
    }
    /* Descriptors the supervisor inherited without close-on-exec must
     * not reach the program either. On Linux 5.11+ one close_range call
     * marks every fd from 3 (4 for a ":hb" child) up close-on-exec (the
     * report pipe already is, and must stay open until execv). Otherwise
     * close them one by one below the open-file limit (at most
     * CLOSE_LIMIT_CAP); EBADF is expected. */
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, (unsigned)first_closed, ~0U,
                CLOSE_RANGE_CLOEXEC) != 0)
#endif
    {
        for (fd = first_closed; fd < s->close_limit; fd++) {
            if (fd != report_fd) {
                (void)close(fd);
            }
        }
    }
    execv(c->spec->argv[0], c->spec->argv);
    child_report(report_fd, STAGE_EXEC, errno);
}

/* stage_name: a start stage as text. */
static const char *stage_name(int stage)
{
    switch (stage) {
    case STAGE_PARENT_DEATH: return "parent_death_signal";
    case STAGE_SIGMASK: return "sigmask";
    case STAGE_SIGPIPE: return "signal_dispositions";
    case STAGE_DUP: return "dup";
    case STAGE_PROCESS_GROUP: return "process_group";
    case STAGE_HEARTBEAT_FD: return "heartbeat_fd";
    case STAGE_EXEC: return "exec";
    default: return "unknown";
    }
}

/* count_slots: children in state st. */
static int count_slots(const sup *s, slot_state st)
{
    int i;
    int n = 0;

    for (i = 0; i < s->opt->child_count; i++) {
        n += s->slots[i].state == st;
    }
    return n;
}

/* after_end: what follows the end of one run (or failed start). */
static void after_end(sup *s, slot *c, supervisor_end end,
                      uint64_t runtime_ns, uint64_t now)
{
    unsigned before = c->failures;
    uint64_t delay;

    if (s->stopping) {
        c->state = SLOT_DONE;
        return;
    }
    if (supervisor_should_restart(end) && c->spec->restart_once) {
        c->state = SLOT_GAVE_UP;
        logf_event(s, "child_not_restarted", " name=%s end=%s reason=once "
                   "note=\"restart disabled for this child (:once)\"",
                   c->spec->name, supervisor_end_name(end));
        return;
    }
    if (!supervisor_should_restart(end)) {
        c->state = SLOT_GAVE_UP;
        logf_event(s, "child_gave_up", " name=%s reason=%s "
                   "note=\"configuration error; not restarted\"",
                   c->spec->name, supervisor_end_name(end));
        return;
    }
    c->failures = supervisor_failures_after(s->t, before, runtime_ns);
    delay = supervisor_backoff_ns(s->t, c->failures);
    c->restart_at_ns = add_sat(now_after(now), delay);
    c->state = SLOT_WAITING;
    logf_event(s, "restart_scheduled", " name=%s failures=%u delay_ns=%"
               PRIu64 " reset=%d", c->spec->name, c->failures, delay,
               before > 0 && c->failures == 1 ? 1 : 0);
    if (c->failures == 1 && c->degraded) {
        /* The run lasted reset_after_ns, but ended before the loop's
         * check_recovered saw it running that long. */
        c->degraded = 0;
        logf_event(s, "child_recovered", " name=%s pid=%ld runtime_ns=%"
                   PRIu64 " note=\"logged at the end of the run\"",
                   c->spec->name, (long)c->pid, runtime_ns);
    }
    if (c->failures >= SUPERVISOR_DEGRADED_FAILURES && !c->degraded) {
        c->degraded = 1;
        logf_event(s, "child_degraded", " name=%s failures=%u last_end=%s "
                   "note=\"failing repeatedly; still retried with backoff; "
                   "see this child's own log for the cause\"",
                   c->spec->name, c->failures, supervisor_end_name(end));
    }
}

/* start_failed: log a start that never reached the program. */
static void start_failed(sup *s, slot *c, const char *stage, int err,
                         uint64_t now)
{
    int exec_stage = strcmp(stage, "exec") == 0;
    int likely_config = exec_stage && supervisor_exec_errno_is_config(err);
    int permanent = exec_stage &&
                    supervisor_start_error_is_permanent(err, c->ever_started);

    logf_event(s, "child_start_failed", " name=%s attempt=%u stage=%s "
               "errno=%d errno_text=\"%s\" likely_config=%d permanent=%d "
               "ran_before=%d", c->spec->name, c->attempts, stage, err,
               strerror(err), likely_config, permanent, c->ever_started);
    after_end(s, c, permanent ? SUPERVISOR_END_START_CONFIG_ERROR
                              : SUPERVISOR_END_START_FAILED, 0, now);
}

/* set_cloexec: add FD_CLOEXEC; 0 or -1 with errno set. */
static int set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);

    return flags < 0 ? -1 : fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

/* close_heartbeat_pair: close whichever ends of a new pipe are open. */
static void close_heartbeat_pair(sup *s, int hb[2])
{
    if (hb[0] >= 0) {
        close_logged(s, hb[0], "heartbeat_pipe");
    }
    if (hb[1] >= 0) {
        close_logged(s, hb[1], "heartbeat_pipe");
    }
    hb[0] = -1;
    hb[1] = -1;
}

/* One heartbeat callback's context: the child and the receive time. */
typedef struct {
    sup *s;
    slot *c;
    uint64_t now;
} hb_ctx;

/* on_heartbeat: one whole message from c's pipe (heartbeat_reader). Only
 * a valid one moves the deadline; the receive time is the supervisor's
 * own clock, never the message's mono_ns. */
static void on_heartbeat(void *ctx, heartbeat_check check,
                         const heartbeat_message *msg)
{
    hb_ctx *h = ctx;
    slot *c = h->c;

    if (check != HEARTBEAT_VALID) {
        c->hb_malformed++;
        h->s->hb_malformed_total++;
        if (c->hb_malformed <= HB_MALFORMED_LOG_MAX) {
            logf_event(h->s, "heartbeat_malformed", " name=%s pid=%ld "
                       "reason=%s count=%" PRIu64 "%s", c->spec->name,
                       (long)c->pid, heartbeat_check_name(check),
                       c->hb_malformed,
                       c->hb_malformed == HB_MALFORMED_LOG_MAX
                           ? " note=\"later ones this run are counted, "
                             "not logged\"" : "");
        }
        return;
    }
    c->hb_valid++;
    c->hb_deadline_ns = add_sat(h->now, h->s->t->hb_timeout_ns);
    if (!c->hb_seen) {
        c->hb_seen = 1;
        c->hb_state = msg->state;
        logf_event(h->s, "heartbeat_first", " name=%s pid=%ld state=%s "
                   "after_ns=%" PRIu64 " next_due_mono_ns=%" PRIu64,
                   c->spec->name, (long)c->pid,
                   heartbeat_state_name(msg->state),
                   h->now >= c->started_ns ? h->now - c->started_ns : 0,
                   c->hb_deadline_ns);
    } else if (msg->state != c->hb_state) {
        logf_event(h->s, "child_state", " name=%s pid=%ld state=%s "
                   "previous=%s", c->spec->name, (long)c->pid,
                   heartbeat_state_name(msg->state),
                   heartbeat_state_name(c->hb_state));
        c->hb_state = msg->state;
    }
}

/*
 * read_heartbeat: read c's pipe until it is empty, or for at most
 * HB_READS_PER_PASS reads (HB_READS_FINAL when final); the rest is read on
 * the next pass. At end-of-file (the
 * child closed it or exited) or a read error, a partial message is
 * discarded and logged, and the pipe is closed; a child still running is
 * then found hung at its deadline. final: the child has been reaped.
 */
static void read_heartbeat(sup *s, slot *c, uint64_t now, int final)
{
    uint8_t buf[HB_READ_CAP];
    hb_ctx h;
    int closing = 0;
    size_t partial;
    unsigned reads = 0;
    unsigned max_reads = final ? HB_READS_FINAL : HB_READS_PER_PASS;

    if (c->hb_fd < 0) {
        return;
    }
    h.s = s;
    h.c = c;
    h.now = now;
    for (;;) {
        ssize_t n;

        if (reads == max_reads) {
            if (final) {
                logf_event(s, "heartbeat_drain_capped", " name=%s pid=%ld "
                           "reads=%u note=\"data still left after the "
                           "child ended; the rest is discarded\"",
                           c->spec->name, (long)c->pid, reads);
            }
            break;        /* running: the rest is read on the next pass */
        }
        reads++;
        n = s->sys->read(c->hb_fd, buf, sizeof buf);

        if (n > 0) {
            heartbeat_reader_feed(&c->hb, buf, (size_t)n, on_heartbeat, &h);
            continue;
        }
        if (n == 0) {
            closing = 1;
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            logf_event(s, "heartbeat_read_failed", " name=%s pid=%ld "
                       "errno=%d", c->spec->name, (long)c->pid, errno);
            closing = 1;
        }
        break;
    }
    if (!closing && !final) {
        return;
    }
    partial = heartbeat_reader_discard(&c->hb);
    if (partial > 0) {
        c->hb_partial++;
        logf_event(s, "heartbeat_partial", " name=%s pid=%ld bytes=%zu "
                   "note=\"an unfinished message was discarded\"",
                   c->spec->name, (long)c->pid, partial);
    }
    /* Not logged here: at an ordinary exit the end-of-file is usually
     * read before waitpid reports the exit. A child that closed the pipe
     * and kept running shows pipe_open=0 in child_hung. */
    close_logged(s, c->hb_fd, "heartbeat_pipe");
    c->hb_fd = -1;
}

/* check_hangs: a running ":hb" child past its deadline is hung: SIGTERM,
 * then SIGKILL after its group's stop timeout. Not called while the
 * supervisor itself is stopping. */
static void check_hangs(sup *s, uint64_t now)
{
    int i;

    for (i = 0; i < s->opt->child_count; i++) {
        slot *c = &s->slots[i];

        if (c->state != SLOT_RUNNING || c->spec->heartbeat_process == 0 ||
            c->term_sent) {
            continue;
        }
        if (!c->hung && now >= c->hb_deadline_ns) {
            c->hung = 1;
            s->hangs++;
            c->hung_kill_at_ns = add_sat(now, c->spec->stop_last
                                                  ? s->t->stop_last_ns
                                                  : s->t->stop_first_ns);
            logf_event(s, "child_hung", " name=%s pid=%ld "
                       "first_heartbeat_seen=%d valid=%" PRIu64
                       " malformed=%" PRIu64 " partial=%" PRIu64
                       " pipe_open=%d deadline_ns=%" PRIu64
                       " detected_mono_ns=%" PRIu64
                       " kill_due_mono_ns=%" PRIu64, c->spec->name,
                       (long)c->pid, c->hb_seen, c->hb_valid,
                       c->hb_malformed, c->hb_partial, c->hb_fd >= 0,
                       c->hb_seen ? s->t->hb_timeout_ns
                                  : s->t->hb_first_ns,
                       now, c->hung_kill_at_ns);
            if (kill(c->pid, SIGTERM) != 0 && errno != ESRCH) {
                logf_event(s, "signal_failed", " name=%s pid=%ld signal=%d "
                           "errno=%d", c->spec->name, (long)c->pid, SIGTERM,
                           errno);
            }
            logf_event(s, "child_term", " name=%s pid=%ld reason=hung",
                       c->spec->name, (long)c->pid);
        } else if (c->hung && !c->kill_sent && now >= c->hung_kill_at_ns) {
            if (kill(c->pid, SIGKILL) != 0 && errno != ESRCH) {
                logf_event(s, "signal_failed", " name=%s pid=%ld signal=%d "
                           "errno=%d", c->spec->name, (long)c->pid, SIGKILL,
                           errno);
            }
            c->kill_sent = 1;
            logf_event(s, "child_kill", " name=%s pid=%ld reason=hung",
                       c->spec->name, (long)c->pid);
        }
    }
}

/* check_recovered: a degraded child that has now run for reset_after_ns
 * is logged as recovered. */
static void check_recovered(sup *s, uint64_t now)
{
    int i;

    for (i = 0; i < s->opt->child_count; i++) {
        slot *c = &s->slots[i];

        if (c->state == SLOT_RUNNING && c->degraded && !c->hung &&
            now >= c->started_ns &&
            now - c->started_ns >= s->t->reset_after_ns) {
            c->degraded = 0;
            logf_event(s, "child_recovered", " name=%s pid=%ld "
                       "runtime_ns=%" PRIu64, c->spec->name, (long)c->pid,
                       now - c->started_ns);
        }
    }
}

/*
 * hb_fd_up: fd moved to a close-on-exec, non-blocking descriptor above
 * SUPERVISOR_HEARTBEAT_FD (the old one is closed). Returns the new fd,
 * or -1 with errno set (fd is then closed too).
 */
static int hb_fd_up(int fd)
{
    int up = fcntl(fd, F_DUPFD_CLOEXEC, SUPERVISOR_HEARTBEAT_FD + 1);
    int err = errno;
    int flags;

    (void)close(fd);
    if (up < 0) {
        errno = err;
        return -1;
    }
    flags = fcntl(up, F_GETFL);
    if (flags < 0 || fcntl(up, F_SETFL, flags | O_NONBLOCK) != 0) {
        err = errno;
        (void)close(up);
        errno = err;
        return -1;
    }
    if (up >= FD_SETSIZE) {
        (void)close(up);
        errno = EMFILE;          /* pselect cannot wait on it */
        return -1;
    }
    return up;
}

/* hb_pipe: a heartbeat pipe whose ends are both above fd 3, close-on-exec
 * and non-blocking. 0, or -1 with errno set and nothing left open. */
static int hb_pipe(int hb[2])
{
    int raw[2];
    int err;

    if (pipe(raw) != 0) {
        return -1;
    }
    hb[0] = hb_fd_up(raw[0]);
    if (hb[0] < 0) {
        err = errno;
        (void)close(raw[1]);
        errno = err;
        return -1;
    }
    hb[1] = hb_fd_up(raw[1]);
    if (hb[1] < 0) {
        err = errno;
        (void)close(hb[0]);
        errno = err;
        return -1;
    }
    return 0;
}

/* spawn: start one child; on failure schedule a retry or give up. */
static void spawn(sup *s, slot *c, uint64_t now)
{
    int p[2];
    int hb[2] = {-1, -1};
    int rep[2];
    size_t got = 0;
    pid_t pid;
    int status;
    int err;

    c->attempts++;
    if (c->attempts > 1) {
        s->restarts++;
    }
    if (c->spec->heartbeat_process != 0 && hb_pipe(hb) != 0) {
        start_failed(s, c, "heartbeat_pipe", errno, now);
        return;
    }
    if (pipe(p) != 0) {
        err = errno;
        close_heartbeat_pair(s, hb);
        start_failed(s, c, "pipe", err, now);
        return;
    }
    if (set_cloexec(p[0]) != 0 || set_cloexec(p[1]) != 0) {
        err = errno;
        close_logged(s, p[0], "report_pipe");
        close_logged(s, p[1], "report_pipe");
        close_heartbeat_pair(s, hb);
        start_failed(s, c, "pipe_cloexec", err, now);
        return;
    }
    pid = fork();
    if (pid < 0) {
        err = errno;
        close_logged(s, p[0], "report_pipe");
        close_logged(s, p[1], "report_pipe");
        close_heartbeat_pair(s, hb);
        start_failed(s, c, "fork", err, now);
        return;
    }
    if (pid == 0) {
        (void)close(p[0]);
        child_exec(s, c, p[1], hb[1]);
    }
    /* Only the child writes heartbeats: without this close, end-of-file
     * would never arrive. */
    if (hb[1] >= 0) {
        close_logged(s, hb[1], "heartbeat_pipe");
        hb[1] = -1;
    }
    /* Both sides call setpgid, so the group exists whichever runs first.
     * EACCES (the child already ran execv) and ESRCH (it already exited)
     * mean the child's own call settled it. */
    if (setpgid(pid, pid) != 0 && errno != EACCES && errno != ESRCH) {
        logf_event(s, "setpgid_failed", " name=%s pid=%ld errno=%d",
                   c->spec->name, (long)pid, errno);
    }
    close_logged(s, p[1], "report_pipe");
    /* Ends at execv (close-on-exec) or with a report. Signals are
     * blocked here, so EINTR is not expected; it is retried anyway. */
    while (got < sizeof rep) {
        ssize_t n = read(p[0], (char *)rep + got, sizeof rep - got);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            logf_event(s, "child_report_failed", " name=%s pid=%ld "
                       "errno=%d note=\"assuming it started\"",
                       c->spec->name, (long)pid, errno);
            break;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    close_logged(s, p[0], "report_pipe");

    if (got == sizeof rep) {
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                log_errno(s, "waitpid_failed", "waitpid_start", errno);
                break;
            }
        }
        if (hb[0] >= 0) {
            close_logged(s, hb[0], "heartbeat_pipe");
        }
        start_failed(s, c, stage_name(rep[0]), rep[1], now);
        return;
    }
    if (got != 0) {
        logf_event(s, "child_report_failed", " name=%s pid=%ld bytes=%zu "
                   "note=\"assuming it started\"", c->spec->name, (long)pid,
                   got);
    }
    c->pid = pid;
    c->state = SLOT_RUNNING;
    c->ever_started = 1;
    c->started_ns = now;
    c->term_sent = 0;
    c->kill_sent = 0;
    c->hb_fd = hb[0];
    c->hb_valid = 0;
    c->hb_malformed = 0;
    c->hb_partial = 0;
    c->hb_seen = 0;
    c->hb_state = HEARTBEAT_STATE_OK;
    c->hung = 0;
    c->hung_kill_at_ns = 0;
    if (hb[0] >= 0) {
        uint64_t started = now;

        /* The first-heartbeat budget starts once execv has succeeded, so
         * fork and exec time is not taken from the child. If the clock
         * read fails, the earlier reading is used (a shorter budget). */
        if (mono_now(&started) != 0 || started < now) {
            started = now;
        }
        heartbeat_reader_init(&c->hb, c->spec->heartbeat_process);
        c->hb_deadline_ns = add_sat(started, s->t->hb_first_ns);
        logf_event(s, "child_start", " name=%s pid=%ld attempt=%u "
                   "heartbeat=%s first_heartbeat_due_ns=%" PRIu64
                   " due_mono_ns=%" PRIu64, c->spec->name, (long)pid,
                   c->attempts,
                   heartbeat_process_name(c->spec->heartbeat_process),
                   s->t->hb_first_ns, c->hb_deadline_ns);
    } else {
        logf_event(s, "child_start", " name=%s pid=%ld attempt=%u",
                   c->spec->name, (long)pid, c->attempts);
    }
}

/* find_pid: the running slot with this pid, or NULL. */
static slot *find_pid(sup *s, pid_t pid)
{
    int i;

    for (i = 0; i < s->opt->child_count; i++) {
        if (s->slots[i].state == SLOT_RUNNING && s->slots[i].pid == pid) {
            return &s->slots[i];
        }
    }
    return NULL;
}

/* log_exit: the child_exit line for one waitpid status. */
static void log_exit(sup *s, const slot *c, int status, uint64_t runtime_ns,
                     supervisor_end end)
{
    int core = 0;
    char hb[128] = "";

#ifdef WCOREDUMP
    core = WIFSIGNALED(status) && WCOREDUMP(status) ? 1 : 0;
#endif
    if (c->spec->heartbeat_process != 0) {
        /* this run's heartbeat summary (malformed ones past the logged
         * ten are only counted) */
        (void)snprintf(hb, sizeof hb, " hb_valid=%" PRIu64
                       " hb_malformed=%" PRIu64 " hb_partial=%" PRIu64,
                       c->hb_valid, c->hb_malformed, c->hb_partial);
    }
    if (WIFSIGNALED(status)) {
        logf_event(s, "child_exit", " name=%s pid=%ld signal=%d core=%d "
                   "runtime_ns=%" PRIu64 " end=%s stop_requested=%d%s",
                   c->spec->name, (long)c->pid, WTERMSIG(status), core,
                   runtime_ns, supervisor_end_name(end),
                   c->term_sent || s->stopping, hb);
    } else {
        logf_event(s, "child_exit", " name=%s pid=%ld exit_status=%d "
                   "runtime_ns=%" PRIu64 " end=%s stop_requested=%d%s",
                   c->spec->name, (long)c->pid,
                   WIFEXITED(status) ? WEXITSTATUS(status) : -1, runtime_ns,
                   supervisor_end_name(end), c->term_sent || s->stopping,
                   hb);
    }
}

/* reap: collect every finished child; 0, or -1 if waitpid failed. */
static int reap(sup *s, uint64_t now)
{
    for (;;) {
        int status;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        slot *c;
        uint64_t runtime;
        supervisor_end end;

        if (pid == 0) {
            return 0;
        }
        if (pid < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECHILD) {
                return 0;
            }
            log_errno(s, "waitpid_failed", "waitpid", errno);
            return -1;
        }
        c = find_pid(s, pid);
        if (c == NULL) {
            logf_event(s, "unknown_child_exit", " pid=%ld", (long)pid);
            continue;
        }
        runtime = now >= c->started_ns ? now - c->started_ns : 0;
        read_heartbeat(s, c, now, 1);
        end = supervisor_classify(status, c->term_sent || s->stopping,
                                  c->kill_sent);
        if (c->hung && !c->term_sent && !s->stopping) {
            end = SUPERVISOR_END_HUNG;   /* stopped because it was hung */
        }
        log_exit(s, c, status, runtime, end);
        c->pid = 0;
        after_end(s, c, end, runtime, now);
    }
}

/* signal_group: send sig to running children of one stop group. */
static void signal_group(sup *s, int last, int sig, const char *event)
{
    int i;

    for (i = 0; i < s->opt->child_count; i++) {
        slot *c = &s->slots[i];

        if (c->state != SLOT_RUNNING || c->spec->stop_last != last ||
            (sig == SIGTERM && c->term_sent) ||
            (sig == SIGKILL && c->kill_sent)) {
            continue;
        }
        if (kill(c->pid, sig) != 0 && errno != ESRCH) {
            logf_event(s, "signal_failed", " name=%s pid=%ld signal=%d "
                       "errno=%d", c->spec->name, (long)c->pid, sig, errno);
        }
        if (sig == SIGTERM) {
            c->term_sent = 1;
        } else {
            c->kill_sent = 1;
        }
        logf_event(s, event, " name=%s pid=%ld group=%s", c->spec->name,
                   (long)c->pid, last ? "last" : "first");
    }
}

/* group_running: running children in a stop group; *unkilled counts
 * those not yet sent SIGKILL. */
static int group_running(const sup *s, int last, int *unkilled)
{
    int i;
    int n = 0;

    *unkilled = 0;
    for (i = 0; i < s->opt->child_count; i++) {
        const slot *c = &s->slots[i];

        if (c->state == SLOT_RUNNING && c->spec->stop_last == last) {
            n++;
            *unkilled += !c->kill_sent;
        }
    }
    return n;
}

/* begin_stop: a stop signal arrived. */
static void begin_stop(sup *s, int sig, uint64_t now)
{
    int i;

    s->stopping = 1;
    logf_event(s, "stop_requested", " signal=%d", sig);
    for (i = 0; i < s->opt->child_count; i++) {
        if (s->slots[i].state == SLOT_WAITING) {
            s->slots[i].state = SLOT_DONE;
            logf_event(s, "restart_cancelled", " name=%s",
                       s->slots[i].spec->name);
        }
    }
    s->phase = 1;
    signal_group(s, 0, SIGTERM, "child_term");
    s->phase_deadline_ns = add_sat(now_after(now), s->t->stop_first_ns);
}

/* advance_stop: move through the stop phases. */
static void advance_stop(sup *s, uint64_t now)
{
    int unkilled;

    if (s->phase == 1) {
        if (group_running(s, 0, &unkilled) == 0) {
            s->phase = 2;
            signal_group(s, 1, SIGTERM, "child_term");
            s->phase_deadline_ns = add_sat(now_after(now),
                                           s->t->stop_last_ns);
        } else if (now >= s->phase_deadline_ns && unkilled > 0) {
            signal_group(s, 0, SIGKILL, "child_kill");
        }
    }
    if (s->phase == 2) {
        if (group_running(s, 1, &unkilled) == 0) {
            s->phase = 3;
        } else if (now >= s->phase_deadline_ns && unkilled > 0) {
            signal_group(s, 1, SIGKILL, "child_kill");
        }
    }
}

/* next_wake: the earliest time something is due. */
static uint64_t next_wake(const sup *s)
{
    uint64_t wake = s->next_heartbeat_ns;
    int unkilled;
    int i;

    if (!s->stopping) {
        for (i = 0; i < s->opt->child_count; i++) {
            const slot *c = &s->slots[i];

            if (c->state == SLOT_WAITING && c->restart_at_ns < wake) {
                wake = c->restart_at_ns;
            }
            if (c->state == SLOT_RUNNING && c->degraded && !c->hung &&
                add_sat(c->started_ns, s->t->reset_after_ns) < wake) {
                wake = add_sat(c->started_ns, s->t->reset_after_ns);
            }
            if (c->state == SLOT_RUNNING && c->spec->heartbeat_process != 0 &&
                !c->term_sent) {
                if (!c->hung && c->hb_deadline_ns < wake) {
                    wake = c->hb_deadline_ns;
                } else if (c->hung && !c->kill_sent &&
                           c->hung_kill_at_ns < wake) {
                    wake = c->hung_kill_at_ns;
                }
            }
        }
    } else if ((s->phase == 1 || s->phase == 2) &&
               group_running(s, s->phase == 2, &unkilled) > 0 &&
               unkilled > 0 && s->phase_deadline_ns < wake) {
        wake = s->phase_deadline_ns;
    }
    return wake;
}

/* heartbeat: the supervisor's own heartbeat line, when due. */
static void heartbeat(sup *s, uint64_t now)
{
    int i;
    int degraded = 0;

    if (now < s->next_heartbeat_ns) {
        return;
    }
    for (i = 0; i < s->opt->child_count; i++) {
        degraded += s->slots[i].degraded &&
                    s->slots[i].state != SLOT_GAVE_UP;
    }
    logf_event(s, "heartbeat", " running=%d waiting=%d gave_up=%d "
               "restarts=%lu degraded=%d hangs=%lu hang_detection=%s "
               "hb_malformed=%" PRIu64,
               count_slots(s, SLOT_RUNNING), count_slots(s, SLOT_WAITING),
               count_slots(s, SLOT_GAVE_UP), s->restarts, degraded,
               s->hangs, s->hb_children > 0 ? "heartbeat" : "none",
               s->hb_malformed_total);
    s->next_heartbeat_ns = add_sat(now, s->t->heartbeat_ns);
}

/* nap: sleep about ns without reading any clock. */
static void nap(uint64_t ns)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ns / NS_PER_S);
    ts.tv_nsec = (long)(ns % NS_PER_S);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* emergency_group: stop one group after a fatal error, timed with
 * nanosleep only (the clock may be the thing that failed). */
static void emergency_group(sup *s, int last, uint64_t limit_ns)
{
    uint64_t waited = 0;
    int unkilled;
    int i;

    signal_group(s, last, SIGTERM, "child_term");
    for (;;) {
        for (i = 0; i < s->opt->child_count; i++) {
            slot *c = &s->slots[i];
            int status;
            pid_t r;

            if (c->state != SLOT_RUNNING || c->spec->stop_last != last) {
                continue;
            }
            r = c->kill_sent ? waitpid(c->pid, &status, 0)
                             : waitpid(c->pid, &status, WNOHANG);
            if (r == c->pid || (r < 0 && errno != EINTR)) {
                if (r == c->pid) {
                    uint64_t end_ns;

                    /* 0 only if the clock itself fails here */
                    if (mono_now(&end_ns) != 0 || end_ns < c->started_ns) {
                        end_ns = c->started_ns;
                    }
                    log_exit(s, c, status, end_ns - c->started_ns,
                             supervisor_classify(status, 1, c->kill_sent));
                } else {
                    log_errno(s, "waitpid_failed", "waitpid_stop", errno);
                }
                c->pid = 0;
                c->state = SLOT_DONE;
            }
        }
        if (group_running(s, last, &unkilled) == 0) {
            return;
        }
        if (waited >= limit_ns) {
            signal_group(s, last, SIGKILL, "child_kill");
            continue;
        }
        nap(EMERGENCY_POLL_NS);
        waited += EMERGENCY_POLL_NS;
    }
}

/* emergency_stop: stop every child after a fatal error. */
static void emergency_stop(sup *s, const char *reason)
{
    int i;

    s->stopping = 1;
    logf_event(s, "emergency_stop", " reason=%s", reason);
    for (i = 0; i < s->opt->child_count; i++) {
        if (s->slots[i].state == SLOT_WAITING) {
            s->slots[i].state = SLOT_DONE;
        }
    }
    emergency_group(s, 0, s->t->stop_first_ns);
    emergency_group(s, 1, s->t->stop_last_ns);
}

/* install_signals: ignore SIGPIPE, catch the stop signals and SIGCHLD,
 * and block all three outside pselect. 0, or -1 (logged). */
static int install_signals(sup *s)
{
    struct sigaction sa;
    sigset_t block;

    memset(&sa, 0, sizeof sa);
    if (sigemptyset(&sa.sa_mask) != 0 || sigemptyset(&block) != 0 ||
        sigaddset(&block, SIGCHLD) != 0 || sigaddset(&block, SIGTERM) != 0 ||
        sigaddset(&block, SIGINT) != 0 || sigaddset(&block, SIGHUP) != 0) {
        log_errno(s, "setup_failed", "sigset", errno);
        return -1;
    }
    if (sigprocmask(SIG_BLOCK, &block, &s->orig_mask) != 0) {
        log_errno(s, "setup_failed", "sigprocmask", errno);
        return -1;
    }
    s->mask_set = 1;
    s->wait_mask = s->orig_mask;
    /* A child always starts with SIGTERM unblocked, even if the
     * supervisor inherited it blocked: SIGTERM is how a child is stopped,
     * and a pending parent-death SIGTERM must end it before execv. */
    s->child_mask = s->orig_mask;
    if (sigdelset(&s->child_mask, SIGTERM) != 0 ||
        sigdelset(&s->wait_mask, SIGCHLD) != 0 ||
        sigdelset(&s->wait_mask, SIGTERM) != 0 ||
        sigdelset(&s->wait_mask, SIGINT) != 0 ||
        sigdelset(&s->wait_mask, SIGHUP) != 0) {
        log_errno(s, "setup_failed", "sigset", errno);
        return -1;
    }
    sa.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &sa, &s->old_pipe) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->handlers_set = 1;
    sa.sa_handler = on_stop;
    if (sigaction(SIGTERM, &sa, &s->old_term) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->handlers_set = 2;
    if (sigaction(SIGINT, &sa, &s->old_int) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->handlers_set = 3;
    sa.sa_handler = on_child;
    if (sigaction(SIGCHLD, &sa, &s->old_chld) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->handlers_set = 4;
    /* SIGHUP is terminal hangup (the controlling terminal or SSH session
     * went away), separate from Ctrl-C (SIGINT). It is a stop request
     * unless the supervisor was started with it ignored (nohup), which
     * is kept. */
    if (sigaction(SIGHUP, NULL, &s->old_hup) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->hup_is_stop = s->old_hup.sa_handler != SIG_IGN;
    sa.sa_handler = s->hup_is_stop ? on_stop : SIG_IGN;
    if (sigaction(SIGHUP, &sa, NULL) != 0) {
        log_errno(s, "setup_failed", "sigaction", errno);
        return -1;
    }
    s->handlers_set = 5;
    return 0;
}

/* restore_signals: undo install_signals (the tests run several
 * supervisors in one process tree). */
static void restore_signals(sup *s)
{
    /* The mask first, while the handlers are still installed: a stop
     * signal that arrived during the final cleanup is then delivered to
     * on_stop and ignored, instead of killing the process (and its exit
     * status) once the old SIG_DFL is back. */
    if (s->mask_set && sigprocmask(SIG_SETMASK, &s->orig_mask, NULL) != 0) {
        log_errno(s, "restore_failed", "sigprocmask", errno);
    }
    if (s->handlers_set >= 5 && sigaction(SIGHUP, &s->old_hup, NULL) != 0) {
        log_errno(s, "restore_failed", "sigaction", errno);
    }
    if (s->handlers_set >= 4 && sigaction(SIGCHLD, &s->old_chld, NULL) != 0) {
        log_errno(s, "restore_failed", "sigaction", errno);
    }
    if (s->handlers_set >= 3 && sigaction(SIGINT, &s->old_int, NULL) != 0) {
        log_errno(s, "restore_failed", "sigaction", errno);
    }
    if (s->handlers_set >= 2 && sigaction(SIGTERM, &s->old_term, NULL) != 0) {
        log_errno(s, "restore_failed", "sigaction", errno);
    }
    if (s->handlers_set >= 1 && sigaction(SIGPIPE, &s->old_pipe, NULL) != 0) {
        log_errno(s, "restore_failed", "sigaction", errno);
    }
}

/* take_lock: open and flock RUN_DIR/supervisor.lock; 0 or -1 (logged). */
static int take_lock(sup *s)
{
    s->lock_fd = openat(s->dir_fd, SUPERVISOR_LOCK_NAME,
                        O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (s->lock_fd < 0) {
        log_errno(s, "lock_failed", "open", errno);
        return -1;
    }
    while (flock(s->lock_fd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;

        if (err == EINTR) {
            continue;
        }
        if (err == EWOULDBLOCK) {
            logf_event(s, "lock_busy", " run_dir=%s note=\"another "
                       "supervisor holds the lock; nothing was changed\"",
                       s->opt->run_dir);
        } else {
            log_errno(s, "lock_failed", "flock", err);
        }
        return -1;
    }
    return 0;
}

/* open_files: /dev/null and every child's log; 0 or -1 (logged). */
static int open_files(sup *s)
{
    char name[SUPERVISOR_NAME_MAX + sizeof SUPERVISOR_LOG_SUFFIX];
    int i;

    s->null_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (s->null_fd < 0) {
        log_errno(s, "open_failed", "open_dev_null", errno);
        return -1;
    }
    for (i = 0; i < s->opt->child_count; i++) {
        (void)snprintf(name, sizeof name, "%s%s", s->slots[i].spec->name,
                       SUPERVISOR_LOG_SUFFIX);
        s->slots[i].log_fd = openat(s->dir_fd, name,
                                    O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
                                    0640);
        if (s->slots[i].log_fd < 0) {
            logf_event(s, "open_failed", " op=open_child_log file=%s "
                       "errno=%d errno_text=\"%s\"", name, errno,
                       strerror(errno));
            return -1;
        }
    }
    return 0;
}

/* run_loop: supervise until stopped (0) or a fatal error (-1). */
static int run_loop(sup *s)
{
    for (;;) {
        uint64_t now;
        uint64_t wake;
        struct timespec ts;
        fd_set readable;
        int nfds;
        int err = mono_now(&now);
        int i;

        if (err != 0) {
            log_errno(s, "clock_failed", "clock_gettime", err);
            return -1;
        }
        /* The stop is noted BEFORE reaping, so a child that exited on
         * the same signal (for example systemd signalling the whole
         * control group) counts as stopped and is never restarted. */
        if (g_stop_signal != 0 && !s->stopping) {
            begin_stop(s, (int)g_stop_signal, now);
        }
        if (reap(s, now) != 0) {
            return -1;
        }
        for (i = 0; i < s->opt->child_count; i++) {
            if (s->slots[i].state == SLOT_RUNNING) {
                read_heartbeat(s, &s->slots[i], now, 0);
            }
        }
        if (s->stopping) {
            advance_stop(s, now);
            if (s->phase == 3) {
                return 0;
            }
        } else {
            check_hangs(s, now);
            check_recovered(s, now);
            for (i = 0; i < s->opt->child_count; i++) {
                if (s->slots[i].state == SLOT_WAITING &&
                    now >= s->slots[i].restart_at_ns) {
                    spawn(s, &s->slots[i], now);
                }
            }
        }
        heartbeat(s, now);

        wake = next_wake(s);
        if (wake <= now) {
            continue;
        }
        wake -= now;
        ts.tv_sec = (time_t)(wake / NS_PER_S);
        ts.tv_nsec = (long)(wake % NS_PER_S);
        FD_ZERO(&readable);
        nfds = 0;
        for (i = 0; i < s->opt->child_count; i++) {
            int fd = s->slots[i].hb_fd;

            if (fd >= 0) {
                FD_SET(fd, &readable);
                nfds = fd + 1 > nfds ? fd + 1 : nfds;
            }
        }
        if (s->sys->pselect(nfds, nfds > 0 ? &readable : NULL, NULL, NULL,
                            &ts, &s->wait_mask) < 0 &&
            errno != EINTR) {
            log_errno(s, "pselect_failed", "pselect", errno);
            return -1;
        }
    }
}

/* supervisor_run_sys: see supervisor_linux_sys.h. */
int supervisor_run_sys(const supervisor_options *opt,
                       const supervisor_timing *timing, FILE *log,
                       const supervisor_sys *sys)
{
    sup s;
    uint64_t now;
    int boot_err;
    int status = 1;
    int i;
    int err;

    memset(&s, 0, sizeof s);
    s.opt = opt;
    s.t = timing;
    s.sys = sys;
    s.log = log;
    s.label = opt->simulated ? "SIMULATED" : "LIVE";
    s.pid = getpid();
    s.dir_fd = -1;
    s.lock_fd = -1;
    s.null_fd = -1;
    /* sysconf is not async-signal-safe, so it is read here, not in the
     * child. A failure or a huge limit falls back to the cap. */
    s.close_limit = sysconf(_SC_OPEN_MAX);
    if (s.close_limit <= 0 || s.close_limit > CLOSE_LIMIT_CAP) {
        s.close_limit = CLOSE_LIMIT_CAP;
    }
    for (i = 0; i < opt->child_count; i++) {
        s.slots[i].spec = &opt->children[i];
        s.slots[i].log_fd = -1;
        s.slots[i].hb_fd = -1;
        s.slots[i].state = SLOT_WAITING;
        s.hb_children += opt->children[i].heartbeat_process != 0;
    }
    g_stop_signal = 0;

    /* Signals first: SIGPIPE must be ignored before the first log write
     * (a closed stdout reader would otherwise kill the supervisor). */
    if (install_signals(&s) != 0) {
        goto cleanup;
    }
    boot_err = read_boot_id(&s);
    if (boot_err == 0) {
        logf_event(&s, "supervisor_start", " pid=%ld boot_id=%s children=%d "
                   "run_dir=%s detects=%s hang_detection=%s "
                   "heartbeat_children=%d parent_death_signal=%s",
                   (long)s.pid, s.boot_id, opt->child_count, opt->run_dir,
                   s.hb_children > 0 ? "exit_signal_and_heartbeat"
                                     : "exit_and_signal",
                   s.hb_children > 0 ? "heartbeat" : "none", s.hb_children,
#ifdef __linux__
                   "SIGTERM"
#else
                   "unsupported"
#endif
                   );
    } else {
        logf_event(&s, "supervisor_start", " pid=%ld boot_id=none "
                   "boot_id_errno=%d children=%d run_dir=%s detects=%s "
                   "hang_detection=%s heartbeat_children=%d "
                   "parent_death_signal=%s", (long)s.pid, boot_err,
                   opt->child_count, opt->run_dir,
                   s.hb_children > 0 ? "exit_signal_and_heartbeat"
                                     : "exit_and_signal",
                   s.hb_children > 0 ? "heartbeat" : "none", s.hb_children,
#ifdef __linux__
                   "SIGTERM"
#else
                   "unsupported"
#endif
                   );
    }

    s.dir_fd = open(opt->run_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (s.dir_fd < 0) {
        logf_event(&s, "run_dir_failed", " run_dir=%s errno=%d "
                   "errno_text=\"%s\"", opt->run_dir, errno,
                   strerror(errno));
        goto cleanup;
    }
    if (take_lock(&s) != 0) {
        goto cleanup;
    }
    read_previous(&s);
    if (write_state(&s, "running") != 0 || open_files(&s) != 0) {
        goto cleanup;
    }
    err = mono_now(&now);
    if (err != 0) {
        log_errno(&s, "clock_failed", "clock_gettime", err);
        goto cleanup;
    }
    for (i = 0; i < opt->child_count; i++) {
        spawn(&s, &s.slots[i], now);
    }
    s.next_heartbeat_ns = now;
    heartbeat(&s, now);

    if (run_loop(&s) != 0) {
        emergency_stop(&s, "fatal_error");
        goto cleanup;
    }
    status = write_state(&s, "stopped") == 0 ? 0 : 1;

cleanup:
    for (i = 0; i < opt->child_count; i++) {
        close_logged(&s, s.slots[i].log_fd, "child_log");
        if (s.slots[i].hb_fd >= 0) {
            close_logged(&s, s.slots[i].hb_fd, "heartbeat_pipe");
        }
    }
    close_logged(&s, s.null_fd, "dev_null");
    close_logged(&s, s.lock_fd, "lock");   /* releases the flock */
    close_logged(&s, s.dir_fd, "run_dir");
    if (s.log_failures > 0) {
        status = 1;
    }
    logf_event(&s, "supervisor_exit", " status=%d log_failures=%lu",
               status, s.log_failures);
    /* Report on stderr while SIGPIPE is still ignored: if stderr is a
     * closed pipe too, this write fails with EPIPE instead of killing
     * the supervisor, so the exit status stays 1. */
    if (s.log_failures > 0) {
        (void)fprintf(stderr, "plant-supervisor: %lu text log write(s) "
                      "failed\n", s.log_failures);
    }
    restore_signals(&s);
    return status;
}

/* supervisor_run: see supervisor_linux.h. */
int supervisor_run(const supervisor_options *opt,
                   const supervisor_timing *timing, FILE *log)
{
    return supervisor_run_sys(opt, timing, log, &supervisor_real_sys);
}
