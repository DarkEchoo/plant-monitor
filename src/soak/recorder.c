#define _POSIX_C_SOURCE 200809L

#include "soak/recorder.h"
#include "recorder_sys.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/*
 * The soak recorder: see soak/recorder.h for what it logs and
 * docs/design.md ("48-hour test records") for why. Every file access goes
 * through r->sys so the tests can use a fake /proc tree and fail calls.
 */

#define PATH_CAP 512
#define CMDLINE_CAP 4096     /* only argv[0] and --sensor matter */
#define STAT_CAP 1024        /* a stat line is about 300 bytes */
#define STATUS_CAP 4096      /* a status file is about 1.4 KiB */
#define READ_CHUNK 4096
#define NS_PER_S UINT64_C(1000000000)
#define NS_PER_MS UINT64_C(1000000)
#define BOOT_ID_REL "sys/kernel/random/boot_id"

/* One process found in a scan, and what was read from it. */
typedef struct instance {
    long pid;
    int stat_errno;
    soak_proc_stat st;
    int rss_errno;
    uint64_t rss_kb;
    int hwm_errno;
    uint64_t hwm_kb;
    int fds_errno;
    uint64_t fds;
} instance;

/* The processes of one role found in a scan. */
typedef struct found_role {
    size_t count;                       /* all found */
    instance inst[SOAK_PER_ROLE_MAX];   /* the first SOAK_PER_ROLE_MAX */
} found_role;

/* A process of ours whose role cannot be told (empty cmdline). */
typedef struct leftover {
    long pid;
    soak_proc_stat st;
} leftover;

/* One scan of /proc. */
typedef struct scan_result {
    int scan_errno;              /* the proc root could not be listed */
    uint64_t scan_errors;        /* that, plus unreadable cmdlines */
    uint64_t cmdline_errors;     /* PIDs whose role could not be told */
    found_role role[SOAK_ROLE_COUNT];
    size_t n_leftovers;
    leftover leftovers[SOAK_PER_ROLE_MAX];
    size_t leftovers_found;
} scan_result;

/* ---- text log lines ---- */

/* data_label: SIMULATED, LIVE or UNKNOWN (see soak/recorder.h). */
static const char *data_label(const soak_recorder *r)
{
    int live = 0;
    size_t i;

    if (r->cfg.simulated) {
        return "SIMULATED";
    }
    for (i = 0; i < SOAK_SOURCE_COUNT; i++) {
        if (r->tail[i].simulated_lines > 0) {
            return "SIMULATED";
        }
        live = live || r->tail[i].live_lines > 0;
    }
    return live ? "LIVE" : "UNKNOWN";
}

/* line_start: label, proc=recorder, the event and the sample time. */
static void line_start(const soak_recorder *r, const char *event)
{
    fprintf(r->out, "%s proc=recorder event=%s", data_label(r), event);
    if (r->now_errno == 0) {
        fprintf(r->out, " mono_ns=%" PRIu64, r->now_ns);
    } else {
        fputs(" mono_ns=none", r->out);
    }
}

/* line_end: the clock error (if any), the newline and a flush. A failed
 * write is sticky. Returns 0 or EIO. */
static int line_end(soak_recorder *r)
{
    if (r->now_errno != 0) {
        fprintf(r->out, " mono_errno=%d", r->now_errno);
    }
    fputc('\n', r->out);
    if (fflush(r->out) != 0 || ferror(r->out)) {
        r->out_failed = 1;
    }
    return r->out_failed ? EIO : 0;
}

/* put_u64: " key=value", or " key=none <err_key>=err". */
static void put_u64(const soak_recorder *r, const char *key,
                    const char *err_key, int err, uint64_t value)
{
    if (err == 0) {
        fprintf(r->out, " %s=%" PRIu64, key, value);
    } else {
        fprintf(r->out, " %s=none %s=%d", key, err_key, err);
    }
}

/* ---- clocks and files ---- */

/* read_clock: a clock in ns, or its errno. */
static int read_clock(const soak_recorder *r, clockid_t clock,
                      uint64_t *ns)
{
    struct timespec ts;

    if (r->sys->clock_gettime(clock, &ts) != 0) {
        return errno != 0 ? errno : EIO;
    }
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L) {
        return ERANGE;
    }
    *ns = (uint64_t)ts.tv_sec * NS_PER_S + (uint64_t)ts.tv_nsec;
    return 0;
}

/* set_now: CLOCK_MONOTONIC for the lines that follow. */
static void set_now(soak_recorder *r)
{
    r->now_errno = read_clock(r, CLOCK_MONOTONIC, &r->now_ns);
}

/* put_realtime: " realtime_ns=..." with a fresh CLOCK_REALTIME read. */
static void put_realtime(const soak_recorder *r)
{
    uint64_t ns = 0;
    int err = read_clock(r, CLOCK_REALTIME, &ns);

    if (err == 0) {
        fprintf(r->out, " realtime_ns=%" PRIu64, ns);
    } else {
        fprintf(r->out, " realtime_ns=none realtime_errno=%d", err);
    }
}

/* path_join: "<a>/<b>" into out, or ENAMETOOLONG. */
static int path_join(char out[PATH_CAP], const char *a, const char *b)
{
    int n = snprintf(out, PATH_CAP, "%s/%s", a, b);

    return n < 0 || n >= PATH_CAP ? ENAMETOOLONG : 0;
}

/*
 * read_file: up to cap bytes of a file from offset 0, retrying EINTR. A
 * failed close is an error too. *full is set when cap bytes were read
 * (the file may be longer). Returns 0 or an errno.
 */
static int read_file(const soak_recorder *r, const char *path, char *buf,
                     size_t cap, size_t *len, int *full)
{
    size_t got = 0;
    int err = 0;
    int fd = r->sys->open(path);

    *len = 0;
    *full = 0;
    if (fd < 0) {
        return errno != 0 ? errno : EIO;
    }
    while (got < cap) {
        ssize_t n = r->sys->pread(fd, buf + got, cap - got, (off_t)got);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = errno != 0 ? errno : EIO;
            break;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    if (r->sys->close(fd) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    *len = got;
    *full = got == cap;
    return err;
}

/* read_pid_file: /<proc_root>/<pid>/<name>. */
static int read_pid_file(const soak_recorder *r, long pid, const char *name,
                         char *buf, size_t cap, size_t *len, int *full)
{
    char path[PATH_CAP];
    int n = snprintf(path, sizeof path, "%s/%ld/%s", r->cfg.proc_root, pid,
                     name);

    if (n < 0 || n >= (int)sizeof path) {
        return ENAMETOOLONG;
    }
    return read_file(r, path, buf, cap, len, full);
}

/* read_stat: /proc/PID/stat parsed. Returns 0 or an errno. */
static int read_stat(const soak_recorder *r, long pid, soak_proc_stat *st)
{
    char buf[STAT_CAP];
    size_t len;
    int full;
    int err = read_pid_file(r, pid, "stat", buf, sizeof buf, &len, &full);

    if (err != 0) {
        return err;
    }
    if (full) {
        return EFBIG;
    }
    return soak_parse_stat(buf, len, st);
}

/*
 * read_boot_id: the boot ID (as capture_socket.c reads it: hex digits and
 * dashes, one line). Returns 0 or an errno.
 */
static int read_boot_id(const soak_recorder *r, char id[SOAK_BOOT_ID_CAP])
{
    char path[PATH_CAP];
    size_t len;
    size_t i;
    int full;
    int err = path_join(path, r->cfg.proc_root, BOOT_ID_REL);

    if (err == 0) {
        err = read_file(r, path, id, SOAK_BOOT_ID_CAP - 1, &len, &full);
    }
    if (err != 0) {
        return err;
    }
    if (full || len == 0) {
        return EINVAL;
    }
    id[len] = '\0';
    for (i = 0; id[i] != '\0'; i++) {
        if (id[i] == '\n' && id[i + 1] == '\0' && i > 0) {
            id[i] = '\0';
            break;
        }
        if (!((id[i] >= '0' && id[i] <= '9') ||
              (id[i] >= 'a' && id[i] <= 'f') || id[i] == '-')) {
            return EINVAL;
        }
    }
    return 0;
}

/* file_size: the size of a file now. Returns 0 or an errno. */
static int file_size(const soak_recorder *r, const char *path,
                     uint64_t *size)
{
    struct stat st;
    int err = 0;
    int fd = r->sys->open(path);

    if (fd < 0) {
        return errno != 0 ? errno : EIO;
    }
    if (r->sys->fstat(fd, &st) != 0) {
        err = errno != 0 ? errno : EIO;
    } else {
        *size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
    }
    if (r->sys->close(fd) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    return err;
}

/* ---- one process ---- */

/* count_fds: the entries of /proc/PID/fd. Returns 0 or an errno. */
static int count_fds(const soak_recorder *r, long pid, uint64_t *count)
{
    char path[PATH_CAP];
    struct dirent *e;
    DIR *dir;
    int err = 0;
    int n = snprintf(path, sizeof path, "%s/%ld/fd", r->cfg.proc_root, pid);

    if (n < 0 || n >= (int)sizeof path) {
        return ENAMETOOLONG;
    }
    dir = r->sys->opendir(path);
    if (dir == NULL) {
        return errno != 0 ? errno : EIO;
    }
    *count = 0;
    for (;;) {
        errno = 0;
        e = r->sys->readdir(dir);
        if (e == NULL) {
            err = errno;
            break;
        }
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
            (*count)++;
        }
    }
    if (r->sys->closedir(dir) != 0 && err == 0) {
        err = errno != 0 ? errno : EIO;
    }
    return err;
}

/* sample_instance: stat, status and fd count of one process. */
static void sample_instance(const soak_recorder *r, instance *in)
{
    char buf[STATUS_CAP];
    size_t len;
    int full;
    int err;

    in->stat_errno = read_stat(r, in->pid, &in->st);
    err = read_pid_file(r, in->pid, "status", buf, sizeof buf, &len, &full);
    if (err == 0 && full) {
        err = EFBIG;
    }
    in->rss_errno = err != 0 ? err
                    : soak_parse_status_kb(buf, len, "VmRSS", &in->rss_kb);
    in->hwm_errno = err != 0 ? err
                    : soak_parse_status_kb(buf, len, "VmHWM", &in->hwm_kb);
    in->fds_errno = count_fds(r, in->pid, &in->fds);
}

/* ---- the /proc scan ---- */

/* pid_of: a /proc entry name that is a PID (digits only), or -1. */
static long pid_of(const char *name)
{
    long v = 0;
    size_t i;

    for (i = 0; name[i] != '\0'; i++) {
        if (name[i] < '0' || name[i] > '9' || i >= 9) {
            return -1;
        }
        v = v * 10 + (name[i] - '0');
    }
    return i > 0 ? v : -1;
}

/* classify_pid: put one PID in its role, as a leftover, or nowhere. */
static void classify_pid(const soak_recorder *r, long pid, scan_result *s)
{
    char buf[CMDLINE_CAP];
    size_t len;
    int full;
    soak_role role;
    int err = read_pid_file(r, pid, "cmdline", buf, sizeof buf, &len, &full);

    if (err == ENOENT || err == ESRCH) {
        return;                   /* it exited during the scan */
    }
    if (err != 0) {
        s->scan_errors++;
        s->cmdline_errors++;
        return;
    }
    role = soak_classify_cmdline(buf, len, &r->cfg.programs);
    if (role != SOAK_ROLE_NONE) {
        found_role *f = &s->role[role];

        if (f->count < SOAK_PER_ROLE_MAX) {
            f->inst[f->count].pid = pid;
        }
        f->count++;
        return;
    }
    if (len == 0) {               /* kernel thread or zombie */
        soak_proc_stat st;

        if (read_stat(r, pid, &st) == 0 && soak_comm_is_ours(st.comm, &r->cfg.programs)) {
            if (s->n_leftovers < SOAK_PER_ROLE_MAX) {
                s->leftovers[s->n_leftovers].pid = pid;
                s->leftovers[s->n_leftovers].st = st;
                s->n_leftovers++;
            }
            s->leftovers_found++;
        }
    }
}

/* scan_proc: find our processes and read each one found. */
static void scan_proc(const soak_recorder *r, scan_result *s)
{
    struct dirent *e;
    DIR *dir;
    int role;
    size_t i;

    memset(s, 0, sizeof *s);
    dir = r->sys->opendir(r->cfg.proc_root);
    if (dir == NULL) {
        s->scan_errno = errno != 0 ? errno : EIO;
        s->scan_errors++;
        return;
    }
    for (;;) {
        long pid;

        errno = 0;
        e = r->sys->readdir(dir);
        if (e == NULL) {
            s->scan_errno = errno;
            break;
        }
        pid = pid_of(e->d_name);
        if (pid > 0) {
            classify_pid(r, pid, s);
        }
    }
    if (r->sys->closedir(dir) != 0 && s->scan_errno == 0) {
        s->scan_errno = errno != 0 ? errno : EIO;
    }
    if (s->scan_errno != 0) {
        s->scan_errors++;
        return;
    }
    for (role = 0; role < SOAK_ROLE_COUNT; role++) {
        found_role *f = &s->role[role];

        for (i = 0; i < f->count && i < SOAK_PER_ROLE_MAX; i++) {
            sample_instance(r, &f->inst[i]);
        }
    }
}

/* role_status: one word for the sample line. */
static const char *role_status(const soak_recorder *r, const scan_result *s,
                               int role)
{
    const found_role *f = &s->role[role];

    if (s->scan_errno != 0 || (f->count == 0 && s->cmdline_errors > 0)) {
        return "unknown";       /* it may be a PID we could not read */
    }
    if (f->count == 0) {
        return r->cfg.expect[role] ? "missing" : "not_expected";
    }
    if (f->count > 1) {
        return "duplicate";
    }
    if (f->inst[0].stat_errno == 0 && f->inst[0].st.state == 'Z') {
        return "zombie";
    }
    if (f->inst[0].stat_errno == 0 &&
        (f->inst[0].st.state == 'T' || f->inst[0].st.state == 't')) {
        return "stopped";
    }
    return "present";
}

/* ---- per-role lines ---- */

/* cpu_ticks: utime + stime. */
static uint64_t cpu_ticks(const soak_proc_stat *st)
{
    return st->utime_ticks + st->stime_ticks;
}

/*
 * cpu_share: the CPU percentage x100 since the last sample of the same
 * process, or NULL with *reason set. dup is nonzero for a duplicate.
 */
static int cpu_share(const soak_recorder *r, const soak_track *t,
                     const instance *in, int dup, int restarted,
                     uint64_t *pct_x100, const char **reason)
{
    uint64_t dt_ns;
    uint64_t dcpu_ns;

    if (dup) {
        *reason = "duplicate";
    } else if (in->stat_errno != 0) {
        *reason = "stat_failed";
    } else if (!t->known) {
        *reason = "first_sample";
    } else if (restarted) {
        *reason = "restarted";
    } else if (r->now_errno != 0 || !t->cpu_known) {
        *reason = "no_clock";
    } else if (r->now_ns <= t->cpu_mono_ns) {
        *reason = "no_time_passed";
    } else if (cpu_ticks(&in->st) < t->cpu_ticks) {
        *reason = "cpu_went_down";
    } else {
        dt_ns = r->now_ns - t->cpu_mono_ns;
        dcpu_ns = (cpu_ticks(&in->st) - t->cpu_ticks) * NS_PER_S /
                  (uint64_t)r->cfg.ticks_per_s;
        *pct_x100 = dcpu_ns * 10000 / dt_ns;
        return 1;
    }
    return 0;
}

/* log_proc: one process line. */
static int log_proc(soak_recorder *r, int role, const instance *in,
                    int dup, int restarted)
{
    const soak_track *t = &r->track[role];
    const char *reason = NULL;
    uint64_t pct = 0;

    line_start(r, "proc");
    fprintf(r->out, " sample=%" PRIu64 " role=%s pid=%ld", r->samples,
            soak_role_name((soak_role)role), in->pid);
    if (dup) {
        fputs(" duplicate=1", r->out);
    }
    if (in->stat_errno == 0) {
        fprintf(r->out, " start_ticks=%" PRIu64 " state=%c cpu_ms=%" PRIu64,
                in->st.start_ticks, in->st.state,
                cpu_ticks(&in->st) * 1000 / (uint64_t)r->cfg.ticks_per_s);
    } else {
        fprintf(r->out, " start_ticks=none state=none cpu_ms=none "
                        "stat_errno=%d", in->stat_errno);
    }
    if (cpu_share(r, t, in, dup, restarted, &pct, &reason)) {
        fprintf(r->out, " cpu_pct_x100=%" PRIu64, pct);
    } else {
        fprintf(r->out, " cpu_pct_x100=none cpu_pct_reason=%s", reason);
    }
    put_u64(r, "rss_kb", "rss_errno", in->rss_errno, in->rss_kb);
    put_u64(r, "hwm_kb", "hwm_errno", in->hwm_errno, in->hwm_kb);
    put_u64(r, "fds", "fds_errno", in->fds_errno, in->fds);
    fprintf(r->out, " restarts=%" PRIu64, t->restarts);
    return line_end(r);
}

/*
 * log_role: the missing, duplicate, restart and proc lines of one role,
 * and the update of what is remembered about it.
 */
static int log_role(soak_recorder *r, const scan_result *s, int role)
{
    const found_role *f = &s->role[role];
    soak_track *t = &r->track[role];
    const instance *in = &f->inst[0];
    int restarted = 0;
    size_t i;

    if (f->count == 0 && s->cmdline_errors > 0) {
        return r->out_failed ? EIO : 0;   /* unknown: not counted missing */
    }
    if (f->count == 0) {
        t->missing_samples++;
        if (r->cfg.expect[role]) {
            line_start(r, "missing");
            fprintf(r->out, " sample=%" PRIu64 " role=%s missing_samples=%"
                    PRIu64, r->samples, soak_role_name((soak_role)role),
                    t->missing_samples);
            return line_end(r);
        }
        return r->out_failed ? EIO : 0;
    }
    if (f->count > 1) {
        if (role != SOAK_ROLE_SUPERVISOR) {
            /* roles hub, light, soil match sources hub, light, soil */
            soak_tail_mark_duplicate(&r->tail[role]);
        }
        line_start(r, "duplicate");
        fprintf(r->out, " sample=%" PRIu64 " role=%s count=%zu", r->samples,
                soak_role_name((soak_role)role), f->count);
        (void)line_end(r);
        for (i = 0; i < f->count && i < SOAK_PER_ROLE_MAX; i++) {
            (void)log_proc(r, role, &f->inst[i], 1, 0);
        }
        return r->out_failed ? EIO : 0;
    }
    if (in->stat_errno != 0) {
        /* Cannot tell which process this is: nothing remembered. */
        return log_proc(r, role, in, 0, 0);
    }
    if (t->known && (t->pid != in->pid ||
                     t->start_ticks != in->st.start_ticks)) {
        restarted = 1;
        t->restarts++;
        line_start(r, "restart");
        fprintf(r->out, " sample=%" PRIu64 " role=%s old_pid=%ld "
                "old_start_ticks=%" PRIu64 " pid=%ld start_ticks=%" PRIu64
                " missing_samples=%" PRIu64 " restarts=%" PRIu64,
                r->samples, soak_role_name((soak_role)role), t->pid,
                t->start_ticks, in->pid, in->st.start_ticks,
                t->missing_samples, t->restarts);
        (void)line_end(r);
    }
    (void)log_proc(r, role, in, 0, restarted);
    t->known = 1;
    t->pid = in->pid;
    t->start_ticks = in->st.start_ticks;
    t->cpu_ticks = cpu_ticks(&in->st);
    t->cpu_known = r->now_errno == 0;
    t->cpu_mono_ns = r->now_ns;
    t->missing_samples = 0;
    return r->out_failed ? EIO : 0;
}

/* ---- the logs ---- */

/* log_read_error: a followed log could not be read this time. */
static void log_read_error(soak_recorder *r, int src, const char *op,
                           int err)
{
    line_start(r, "log_error");
    fprintf(r->out, " sample=%" PRIu64 " source=%s file=%s op=%s errno=%d",
            r->samples, soak_source_name((soak_source)src),
            r->cfg.log_path[src], op, err);
    (void)line_end(r);
}

/*
 * read_log: feed the bytes added to one log since the last sample, up to
 * its size now. A shorter file is reported and read again from byte 0.
 */
static void read_log(soak_recorder *r, int src)
{
    soak_tail *t = &r->tail[src];
    char buf[READ_CHUNK];
    struct stat st;
    uint64_t size;
    int replaced;
    int err = 0;
    int fd = r->sys->open(r->cfg.log_path[src]);

    if (fd < 0) {
        log_read_error(r, src, "open", errno != 0 ? errno : EIO);
        return;
    }
    if (r->sys->fstat(fd, &st) != 0) {
        log_read_error(r, src, "fstat", errno != 0 ? errno : EIO);
        goto close_fd;
    }
    size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
    replaced = r->log_id_known[src] &&
               (r->log_dev[src] != (uint64_t)st.st_dev ||
                r->log_ino[src] != (uint64_t)st.st_ino);
    if (replaced || size < t->offset_bytes) {
        line_start(r, "log_truncated");
        fprintf(r->out, " sample=%" PRIu64 " source=%s file=%s size_bytes=%"
                PRIu64 " offset_bytes=%" PRIu64 " reason=%s", r->samples,
                soak_source_name((soak_source)src), r->cfg.log_path[src],
                size, t->offset_bytes, replaced ? "replaced" : "shorter");
        (void)line_end(r);
        soak_tail_truncated(t);
    }
    r->log_id_known[src] = 1;
    r->log_dev[src] = (uint64_t)st.st_dev;
    r->log_ino[src] = (uint64_t)st.st_ino;
    while (t->offset_bytes < size) {
        uint64_t want = size - t->offset_bytes;
        ssize_t n = r->sys->pread(fd, buf,
                                  want < sizeof buf ? (size_t)want
                                                    : sizeof buf,
                                  (off_t)t->offset_bytes);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = errno != 0 ? errno : EIO;
            log_read_error(r, src, "pread", err);
            break;
        }
        if (n == 0) {
            break;                       /* cut while reading */
        }
        soak_tail_feed(t, buf, (size_t)n);
    }
close_fd:
    if (r->sys->close(fd) != 0) {
        log_read_error(r, src, "close", errno != 0 ? errno : EIO);
    }
}

/* log_events: the cumulative event and counter totals of one log. */
static void log_events(soak_recorder *r, int src)
{
    const soak_tail *t = &r->tail[src];
    size_t i;

    line_start(r, "events");
    fprintf(r->out, " sample=%" PRIu64 " source=%s file=%s lines=%" PRIu64
            " live=%" PRIu64 " simulated=%" PRIu64 " unlabeled=%" PRIu64
            " long=%" PRIu64 " no_event=%" PRIu64 " other_event=%" PRIu64
            " truncations=%" PRIu64 " offset_bytes=%" PRIu64
            " partial_bytes=%zu", r->samples,
            soak_source_name((soak_source)src), r->cfg.log_path[src],
            t->lines, t->live_lines, t->simulated_lines, t->unlabeled_lines,
            t->long_lines, t->no_event_lines, t->other_event_lines,
            t->truncations, t->offset_bytes, t->partial_len);
    for (i = 0; i < t->n_events; i++) {
        fprintf(r->out, " ev_%s=%" PRIu64, t->events[i].name,
                t->events[i].lines);
    }
    (void)line_end(r);

    line_start(r, "counters");
    fprintf(r->out, " sample=%" PRIu64 " source=%s runs=%" PRIu64
            " counter_lines=%" PRIu64 " unexpected_resets=%" PRIu64
            " duplicate_samples=%" PRIu64 " missing_values=%" PRIu64
            " valid=%d", r->samples, soak_source_name((soak_source)src),
            t->runs, t->counter_lines, t->unexpected_resets,
            t->duplicate_writers, t->missing_counter_values,
            soak_tail_counters_valid(t));
    for (i = 0; i < soak_tail_counter_count((soak_source)src); i++) {
        fprintf(r->out, " %s=%" PRIu64,
                soak_tail_counter_name((soak_source)src, i),
                soak_tail_counter_total(t, i));
    }
    (void)line_end(r);
}

/* ---- public ---- */

/* soak_begin: see soak/recorder.h. */
int soak_begin(soak_recorder *r, const soak_config *cfg, FILE *out,
               const soak_sys *sys)
{
    int role;
    int src;
    int err;
    int first = 1;

    if (cfg->ticks_per_s <= 0 || cfg->interval_ns == 0 ||
        cfg->proc_root == NULL) {
        return EINVAL;
    }
    memset(r, 0, sizeof *r);
    r->cfg = *cfg;
    if (r->cfg.programs.hub == NULL) {
        r->cfg.programs.hub = soak_default_programs.hub;
    }
    if (r->cfg.programs.capture == NULL) {
        r->cfg.programs.capture = soak_default_programs.capture;
    }
    if (r->cfg.programs.supervisor == NULL) {
        r->cfg.programs.supervisor = soak_default_programs.supervisor;
    }
    r->sys = sys;
    r->out = out;
    for (src = 0; src < SOAK_SOURCE_COUNT; src++) {
        soak_tail_init(&r->tail[src], (soak_source)src);
    }
    set_now(r);
    r->boot_errno = read_boot_id(r, r->boot_id);

    line_start(r, "start");
    fprintf(r->out, " pid=%ld", sys->getpid());
    if (r->boot_errno == 0) {
        fprintf(r->out, " boot_id=%s", r->boot_id);
    } else {
        fprintf(r->out, " boot_id=none boot_errno=%d", r->boot_errno);
    }
    put_realtime(r);
    fprintf(r->out, " interval_ns=%" PRIu64 " max_samples=%" PRIu64
            " proc_root=%s ticks_per_s=%ld expect=", cfg->interval_ns,
            cfg->max_samples, cfg->proc_root, cfg->ticks_per_s);
    for (role = 0; role < SOAK_ROLE_COUNT; role++) {
        if (cfg->expect[role]) {
            fprintf(r->out, "%s%s", first ? "" : ",",
                    soak_role_name((soak_role)role));
            first = 0;
        }
    }
    if (first) {
        fputs("none", r->out);
    }
    for (src = 0; src < SOAK_SOURCE_COUNT; src++) {
        fprintf(r->out, " %s_log=%s", soak_source_name((soak_source)src),
                cfg->log_path[src] != NULL ? cfg->log_path[src] : "none");
    }
    /* What each log held already: those lines are counted too, so a
     * soak should start on new logs (docs/design.md). */
    for (src = 0; src < SOAK_SOURCE_COUNT; src++) {
        uint64_t size = 0;
        char key[32];

        if (cfg->log_path[src] == NULL) {
            continue;
        }
        (void)snprintf(key, sizeof key, "%s_log_start_bytes",
                       soak_source_name((soak_source)src));
        fprintf(r->out, " %s=", key);
        err = file_size(r, cfg->log_path[src], &size);
        if (err == 0) {
            fprintf(r->out, "%" PRIu64, size);
        } else {
            fprintf(r->out, "none %s_log_start_errno=%d",
                    soak_source_name((soak_source)src), err);
        }
    }
    fprintf(r->out, " hub_program=%s capture_program=%s "
            "supervisor_program=%s", r->cfg.programs.hub,
            r->cfg.programs.capture, r->cfg.programs.supervisor);
    return line_end(r);
}

/* soak_sample: see soak/recorder.h. */
int soak_sample(soak_recorder *r, int final)
{
    scan_result s;
    size_t matched = 0;
    size_t i;
    int role;
    int src;

    if (r->out_failed) {
        return EIO;
    }
    r->samples++;
    set_now(r);
    /* The logs first, so this sample's lines all carry the label of
     * everything read so far. */
    for (src = 0; src < SOAK_SOURCE_COUNT; src++) {
        if (r->cfg.log_path[src] != NULL) {
            read_log(r, src);
        }
    }
    scan_proc(r, &s);
    for (role = 0; role < SOAK_ROLE_COUNT; role++) {
        matched += s.role[role].count;
    }

    line_start(r, "sample");
    fprintf(r->out, " sample=%" PRIu64, r->samples);
    put_realtime(r);
    for (role = 0; role < SOAK_ROLE_COUNT; role++) {
        fprintf(r->out, " %s=%s", soak_role_name((soak_role)role),
                role_status(r, &s, role));
    }
    fprintf(r->out, " matched=%zu unclassified=%zu scan_errors=%" PRIu64,
            matched, s.leftovers_found, s.scan_errors);
    if (s.scan_errno != 0) {
        fprintf(r->out, " scan_errno=%d", s.scan_errno);
    }
    if (final) {
        fputs(" final=1", r->out);
    }
    (void)line_end(r);

    if (s.scan_errno == 0) {
        for (role = 0; role < SOAK_ROLE_COUNT; role++) {
            (void)log_role(r, &s, role);
        }
        for (i = 0; i < s.n_leftovers; i++) {
            line_start(r, "unclassified");
            fprintf(r->out, " sample=%" PRIu64 " pid=%ld comm=%s state=%c",
                    r->samples, s.leftovers[i].pid, s.leftovers[i].st.comm,
                    s.leftovers[i].st.state);
            (void)line_end(r);
        }
    }
    for (src = 0; src < SOAK_SOURCE_COUNT; src++) {
        if (r->cfg.log_path[src] != NULL) {
            log_events(r, src);
        }
    }
    return r->out_failed ? EIO : 0;
}

/* soak_end: see soak/recorder.h. */
int soak_end(soak_recorder *r, soak_stop_reason reason)
{
    char id[SOAK_BOOT_ID_CAP];
    int err;

    set_now(r);
    err = read_boot_id(r, id);
    line_start(r, "stop");
    fprintf(r->out, " reason=%s samples=%" PRIu64 " late_wakeups=%" PRIu64
            " missed_samples=%" PRIu64, soak_stop_reason_name(reason),
            r->samples, r->late_wakeups, r->missed_samples);
    if (err == 0) {
        fprintf(r->out, " boot_id=%s", id);
    } else {
        fprintf(r->out, " boot_id=none boot_errno=%d", err);
    }
    if (err != 0 || r->boot_errno != 0) {
        fputs(" boot_changed=unknown", r->out);
    } else {
        fprintf(r->out, " boot_changed=%d", strcmp(id, r->boot_id) != 0);
    }
    put_realtime(r);
    return line_end(r);
}

/* soak_run: see soak/recorder.h. */
int soak_run(soak_recorder *r, const soak_config *cfg, FILE *out,
             const soak_sys *sys)
{
    uint64_t deadline;
    int err = soak_begin(r, cfg, out, sys);

    if (err != 0) {
        return err;
    }
    if (soak_sample(r, 0) != 0) {
        return EIO;
    }
    /* Absolute deadlines from the first sample, so waits do not drift.
     * Without CLOCK_MONOTONIC there is no schedule to keep: stop. */
    if (r->now_errno != 0) {
        err = r->now_errno;
        line_start(r, "clock_error");
        fprintf(r->out, " sample=%" PRIu64 " errno=%d", r->samples, err);
        (void)line_end(r);
        (void)soak_end(r, SOAK_STOP_ERROR);
        return err;
    }
    deadline = r->now_ns + cfg->interval_ns;
    while (cfg->max_samples == 0 || r->samples < cfg->max_samples) {
        int stop = 0;
        uint64_t now;

        err = sys->wait_until(deadline, &stop);
        if (err != 0) {
            set_now(r);
            line_start(r, "wait_error");
            fprintf(r->out, " sample=%" PRIu64 " errno=%d", r->samples, err);
            (void)line_end(r);
            (void)soak_end(r, SOAK_STOP_ERROR);
            return err;
        }
        if (stop) {
            if (soak_sample(r, 1) != 0) {
                return EIO;
            }
            return soak_end(r, SOAK_STOP_SIGNAL);
        }
        if (read_clock(r, CLOCK_MONOTONIC, &now) == 0 &&
            now >= deadline + cfg->interval_ns) {
            /* Woke a whole interval late (suspend, overload): skip the
             * missed slots, say how many, and keep the grid. */
            uint64_t missed = (now - deadline) / cfg->interval_ns;

            r->late_wakeups++;
            r->missed_samples += missed;
            r->now_ns = now;
            r->now_errno = 0;
            line_start(r, "late");
            fprintf(r->out, " sample=%" PRIu64 " missed_samples=%" PRIu64,
                    r->samples, missed);
            (void)line_end(r);
            deadline += missed * cfg->interval_ns;
        }
        deadline += cfg->interval_ns;
        if (soak_sample(r, 0) != 0) {
            return EIO;
        }
    }
    return soak_end(r, SOAK_STOP_SAMPLES);
}

/* soak_stop_reason_name: see soak/recorder.h. */
const char *soak_stop_reason_name(soak_stop_reason reason)
{
    switch (reason) {
    case SOAK_STOP_SIGNAL: return "signal";
    case SOAK_STOP_SAMPLES: return "samples";
    case SOAK_STOP_ERROR: return "error";
    }
    return "unknown";
}
