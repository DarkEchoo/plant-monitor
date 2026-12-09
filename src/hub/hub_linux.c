/*
 * src/hub/hub_linux.c: plant-hub process: builds the hub.sock and hub.lock
 * paths, takes the single-instance flock, runs storage recovery, listens
 * on the Unix-domain socket, and runs one single-threaded pselect loop
 * (stop signals are blocked except inside pselect) that accepts
 * connections, reads bytes into the hub core, runs the flush and heartbeat
 * timers and handles the planned shutdown. Sends heartbeat v1 messages
 * with --heartbeat-fd. Contract and startup order: hub/hub_linux.h.
 */

#define _POSIX_C_SOURCE 200809L
/* flock() is BSD, not POSIX: glibc declares it under _DEFAULT_SOURCE. */
#define _DEFAULT_SOURCE

#include "hub/hub_linux.h"

#include "hub/hub.h"
#include "ipc/heartbeat.h"
#include "sensors/capture.h"
#include "sensors/capture_linux.h"
#include "storage/log_writer.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define NSEC_PER_SEC INT64_C(1000000000)
#define PATH_CAP 4096
#define READ_CHUNK_BYTES 4096
#define READS_PER_WAKE 16      /* per connection, so one cannot starve */
#define ACCEPTS_PER_WAKE 16
#define BOOT_ID_PATH "/proc/sys/kernel/random/boot_id"

/* One run of the hub process. */
typedef struct {
    hub core;
    capture_env env;
    const char *dir;
    int lock_fd;
    int listen_fd;
    int socket_bound;           /* we created DIR/hub.sock: remove it */
    int accept_paused;          /* until the next heartbeat */
    uint64_t accept_resume_ns;
    char sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    char lock_path[PATH_CAP];
    int hb_fd;                  /* --heartbeat-fd, or -1; never closed */
    uint64_t hb_sent;           /* heartbeat messages written */
    uint64_t hb_skipped_full;   /* EAGAIN: skipped */
} hub_proc;

/* ---- small helpers ---- */

/* fatal: true for a status that stops the hub. */
static int fatal(hub_status st)
{
    return st == HUB_STORAGE_FAILED || st == HUB_LOG_FAILED ||
           st == HUB_PROCESS_FAILED;
}

/* failed_with: log a failed call, then report a process failure. */
static hub_status failed_with(hub_proc *p, const char *event,
                              const char *op, int err);

/* read_ns: one clock in nanoseconds; 0 or an errno. */
static int read_ns(const capture_env *env, capture_clock clock,
                   int64_t *out)
{
    struct timespec ts;
    int err = env->read_clock(env->ctx, clock, &ts);

    if (err != 0) {
        return err;
    }
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= NSEC_PER_SEC ||
        (int64_t)ts.tv_sec > (INT64_MAX - ts.tv_nsec) / NSEC_PER_SEC) {
        return ERANGE;
    }
    *out = (int64_t)ts.tv_sec * NSEC_PER_SEC + ts.tv_nsec;
    return 0;
}

/* set_time: read CLOCK_MONOTONIC into the core; 0 or the errno. */
static int set_time(hub_proc *p)
{
    int64_t ns = 0;
    int err = read_ns(&p->env, CAPTURE_CLOCK_MONOTONIC, &ns);

    hub_set_time(&p->core, (uint64_t)ns, err);
    return err;
}

/* log_errno: one "<event> op=<op> errno=<n> errno_text=..." line. */
static hub_status log_errno(hub_proc *p, const char *event, const char *op,
                            int err)
{
    return hub_logf(&p->core, event, " op=%s errno=%d errno_text=\"%s\"",
                    op, err, strerror(err));
}

/* failed_with: see the declaration above. */
static hub_status failed_with(hub_proc *p, const char *event,
                              const char *op, int err)
{
    (void)log_errno(p, event, op, err);
    return HUB_PROCESS_FAILED;
}

/*
 * stop_pending: a stop was requested, or SIGTERM/SIGINT is pending. On
 * Linux, pselect that finds a descriptor ready restores the blocked mask
 * without running a pending handler, so under a steady stream of data
 * the flag alone could stay unset indefinitely.
 */
static int stop_pending(hub_proc *p)
{
    sigset_t pending;

    if (p->env.stop_requested(p->env.ctx)) {
        return 1;
    }
    if (sigpending(&pending) != 0) {
        (void)log_errno(p, "signal_error", "sigpending", errno);
        return 0;
    }
    return sigismember(&pending, SIGTERM) == 1 ||
           sigismember(&pending, SIGINT) == 1;
}

/* mono_clock: hub_clock_fn for the core: CLOCK_MONOTONIC. */
static int mono_clock(void *ctx, uint64_t *ns)
{
    hub_proc *p = ctx;
    int64_t v = 0;
    int err = read_ns(&p->env, CAPTURE_CLOCK_MONOTONIC, &v);

    *ns = (uint64_t)v;
    return err;
}

/*
 * by_age: the open slots in order of connection number, oldest first,
 * so an old connection's end-of-file is handled before a newer
 * connection for the same sensor is read. Returns how many.
 */
static int by_age(const hub *h, int order[HUB_MAX_CONNECTIONS])
{
    int n = 0;
    int i;

    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        int j;

        if (!h->conns[i].in_use) {
            continue;
        }
        for (j = n; j > 0 && h->conns[order[j - 1]].id > h->conns[i].id;
             j--) {
            order[j] = order[j - 1];
        }
        order[j] = i;
        n++;
    }
    return n;
}

/* close_fd: close fd, logging a failure (never retried: see log_writer). */
static hub_status close_fd(hub_proc *p, int fd, const char *what)
{
    if (close(fd) != 0) {
        return log_errno(p, "close_error", what, errno);
    }
    return HUB_OK;
}

/* set_flags: make fd non-blocking and close-on-exec; 0 or an errno. */
static int set_flags(int fd)
{
    int fl = fcntl(fd, F_GETFL);

    if (fl == -1 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) == -1) {
        return errno;
    }
    fl = fcntl(fd, F_GETFD);
    if (fl == -1 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) == -1) {
        return errno;
    }
    return 0;
}

/* ---- heartbeats to plant-supervisor ---- */

/*
 * check_heartbeat_fd: startup step 0 in hub_linux.h. Returns 0 (usable,
 * now non-blocking, or no --heartbeat-fd), 2 (not usable: a
 * configuration error) or 1 (a system call failed); all logged.
 */
static int check_heartbeat_fd(hub_proc *p)
{
    const char *reason = NULL;
    const char *op = NULL;
    struct stat st;
    int err = 0;
    int fl;

    if (p->hb_fd < 0) {
        return 0;
    }
    fl = fcntl(p->hb_fd, F_GETFL);
    if (fl == -1) {
        err = errno;
        if (err == EBADF) {
            reason = "not_open";
        } else {
            op = "fcntl_getfl";
        }
    } else if ((fl & O_ACCMODE) == O_RDONLY) {
        reason = "not_writable";
    } else if (fstat(p->hb_fd, &st) != 0) {
        err = errno;
        op = "fstat";
    } else if (!S_ISFIFO(st.st_mode)) {
        reason = "not_pipe";
    } else if ((fl & O_NONBLOCK) == 0 &&
               fcntl(p->hb_fd, F_SETFL, fl | O_NONBLOCK) == -1) {
        err = errno;
        op = "fcntl_setfl";
    }
    if (reason != NULL) {
        (void)hub_logf(&p->core, "heartbeat_fd_invalid",
                       " fd=%d reason=%s errno=%d note=\"configuration "
                       "error: --heartbeat-fd must be the write end of a "
                       "pipe\"", p->hb_fd, reason, err);
        return 2;
    }
    if (op != NULL) {
        (void)hub_logf(&p->core, "heartbeat_fd_error",
                       " fd=%d op=%s errno=%d errno_text=\"%s\"", p->hb_fd,
                       op, err, strerror(err));
        return 1;
    }
    return hub_logf(&p->core, "heartbeat_fd",
                    " fd=%d process=%s period_ns=%" PRIu64, p->hb_fd,
                    heartbeat_process_name(HEARTBEAT_PROCESS_HUB),
                    HUB_HEARTBEAT_PERIOD_NS) == HUB_OK ? 0 : 1;
}

/*
 * send_heartbeat: one contract v1 message on the heartbeat pipe (none
 * without --heartbeat-fd), stamped with the time on the heartbeat line
 * just logged. Returns HUB_OK (also when the pipe was full and the
 * message skipped), HUB_LOG_FAILED, or HUB_PROCESS_FAILED when the pipe
 * failed (logged). See hub_linux.h.
 */
static hub_status send_heartbeat(hub_proc *p)
{
    uint8_t msg[HEARTBEAT_MESSAGE_BYTES];
    uint64_t mono_ns = p->core.now_errno == 0 ? p->core.now_ns : 0;
    ssize_t n;
    int err;

    if (p->hb_fd < 0) {
        return HUB_OK;
    }
    if (heartbeat_encode(HEARTBEAT_PROCESS_HUB, HEARTBEAT_STATE_OK, mono_ns,
                         msg) != 0) {
        return failed_with(p, "heartbeat_pipe_failed", "encode", EINVAL);
    }
    do {
        n = write(p->hb_fd, msg, sizeof msg);
    } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)sizeof msg) {
        p->hb_sent++;
        return HUB_OK;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        err = errno;
        p->hb_skipped_full++;
        return hub_logf(&p->core, "heartbeat_pipe_full",
                        " fd=%d errno=%d errno_text=\"%s\" sent=%" PRIu64
                        " skipped_full=%" PRIu64 " note=\"the supervisor "
                        "is not reading; this heartbeat was skipped\"",
                        p->hb_fd, err, strerror(err), p->hb_sent,
                        p->hb_skipped_full);
    }
    err = n < 0 ? errno : EIO;   /* a short write breaks the framing */
    if (err == 0) {
        err = EIO;
    }
    (void)hub_logf(&p->core, "heartbeat_pipe_failed",
                   " fd=%d errno=%d errno_text=\"%s\" written=%zd sent=%"
                   PRIu64 " skipped_full=%" PRIu64 " note=\"the hub stops "
                   "(exit 1)\"", p->hb_fd, err, strerror(err), n,
                   p->hb_sent, p->hb_skipped_full);
    return HUB_PROCESS_FAILED;
}

/*
 * run_timers: hub_timers, then a pipe heartbeat if it logged a heartbeat
 * line (it moves next_heartbeat_ns exactly then).
 */
static hub_status run_timers(hub_proc *p)
{
    uint64_t due = p->core.next_heartbeat_ns;
    hub_status st = hub_timers(&p->core);

    if (fatal(st) || p->core.next_heartbeat_ns == due) {
        return st;
    }
    return send_heartbeat(p);
}

/* ---- startup ---- */

/* log_boot_id: the boot ID, or none and the errno. */
static hub_status log_boot_id(hub_proc *p)
{
    char id[64];
    ssize_t n;
    size_t i;
    int fd = open(BOOT_ID_PATH, O_RDONLY | O_CLOEXEC);
    int err = 0;

    if (fd < 0) {
        return hub_logf(&p->core, "boot_id", " boot_id=none boot_id_errno=%d",
                        errno);
    }
    do {
        n = read(fd, id, sizeof id - 1);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        err = errno;
    }
    if (close(fd) != 0 && err == 0) {
        err = errno;
    }
    if (err != 0 || n <= 0) {
        return hub_logf(&p->core, "boot_id", " boot_id=none boot_id_errno=%d",
                        err != 0 ? err : EIO);
    }
    id[n] = '\0';
    for (i = 0; id[i] != '\0'; i++) {
        if (id[i] == '\n') {
            id[i] = '\0';
            break;
        }
        if (!((id[i] >= '0' && id[i] <= '9') ||
              (id[i] >= 'a' && id[i] <= 'f') || id[i] == '-')) {
            return hub_logf(&p->core, "boot_id",
                            " boot_id=none boot_id_errno=%d", EINVAL);
        }
    }
    return hub_logf(&p->core, "boot_id", " boot_id=%s", id);
}

/* make_paths: the socket and lock paths; -1 if the socket's is too long. */
static int make_paths(hub_proc *p)
{
    int n = snprintf(p->sock_path, sizeof p->sock_path, "%s/%s", p->dir,
                     HUB_SOCKET_NAME);

    if (n < 0 || (size_t)n >= sizeof p->sock_path) {
        (void)hub_logf(&p->core, "socket_path_too_long",
                       " dir=%s max_bytes=%zu", p->dir,
                       sizeof p->sock_path - 1);
        return -1;
    }
    n = snprintf(p->lock_path, sizeof p->lock_path, "%s/%s", p->dir,
                 HUB_LOCK_NAME);
    if (n < 0 || (size_t)n >= sizeof p->lock_path) {
        (void)hub_logf(&p->core, "lock_path_too_long", " dir=%s", p->dir);
        return -1;
    }
    return 0;
}

/* take_lock: non-blocking flock on DIR/hub.lock; 0 or -1 (logged). */
static int take_lock(hub_proc *p)
{
    p->lock_fd = open(p->lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (p->lock_fd < 0) {
        (void)log_errno(p, "lock_error", "open", errno);
        return -1;
    }
    if (flock(p->lock_fd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;

        if (err == EWOULDBLOCK) {
            (void)hub_logf(&p->core, "lock_busy",
                           " lock=%s reason=another_hub", p->lock_path);
        } else {
            (void)log_errno(p, "lock_error", "flock", err);
        }
        (void)close_fd(p, p->lock_fd, "lock");
        p->lock_fd = -1;
        return -1;
    }
    return hub_logf(&p->core, "lock_taken", " lock=%s", p->lock_path) ==
                   HUB_OK ? 0 : -1;
}

/* check_mixed: refuse a .log file of the other mode; 0 or -1 (logged). */
static int check_mixed(hub_proc *p)
{
    size_t prefix = strlen(STORAGE_LOG_SIMULATED_PREFIX);
    struct dirent *e;
    DIR *d = opendir(p->dir);
    int bad = 0;

    if (d == NULL) {
        (void)log_errno(p, "dir_error", "opendir", errno);
        return -1;
    }
    for (;;) {
        size_t len;
        int simulated;

        errno = 0;
        e = readdir(d);
        if (e == NULL) {
            if (errno != 0) {
                (void)log_errno(p, "dir_error", "readdir", errno);
                bad = 1;
            }
            break;
        }
        len = strlen(e->d_name);
        if (len < 4 || strcmp(e->d_name + len - 4, ".log") != 0) {
            continue;
        }
        simulated = strncmp(e->d_name, STORAGE_LOG_SIMULATED_PREFIX,
                            prefix) == 0;
        if (simulated != p->core.simulated) {
            (void)hub_logf(&p->core, "mixed_logs",
                           " file=%s file_mode=%s hub_mode=%s", e->d_name,
                           simulated ? "SIMULATED" : "LIVE",
                           p->core.simulated ? "SIMULATED" : "LIVE");
            bad = 1;
            break;
        }
    }
    if (closedir(d) != 0) {
        (void)log_errno(p, "dir_error", "closedir", errno);
        bad = 1;
    }
    return bad ? -1 : 0;
}

/*
 * check_socket_path: 1 if DIR/hub.sock is a stale socket to remove, 0 if
 * absent, -1 if it is something else or cannot be checked (logged).
 */
static int check_socket_path(hub_proc *p)
{
    struct stat st;

    if (lstat(p->sock_path, &st) != 0) {
        if (errno == ENOENT) {
            return 0;
        }
        (void)log_errno(p, "socket_error", "lstat", errno);
        return -1;
    }
    if (!S_ISSOCK(st.st_mode)) {
        (void)hub_logf(&p->core, "socket_path_not_socket", " path=%s",
                       p->sock_path);
        return -1;
    }
    return 1;
}

/* open_storage: read the START clocks and open the shared log. */
static hub_status open_storage(hub_proc *p, FILE *log)
{
    hub_start start;
    int trust_err = 0;

    memset(&start, 0, sizeof start);
    start.wall_errno = read_ns(&p->env, CAPTURE_CLOCK_WALL, &start.wall_ns);
    start.mono_errno = read_ns(&p->env, CAPTURE_CLOCK_MONOTONIC,
                               &start.mono_ns);
    start.trust = p->env.check_clock_trust(p->env.ctx, &trust_err);
    start.read_clock = mono_clock;
    start.clock_ctx = p;
    return hub_open(&p->core, log, p->dir, p->core.simulated, &start, NULL);
}

/* listen_socket: remove a stale socket, then bind and listen. */
static hub_status listen_socket(hub_proc *p, int stale)
{
    struct sockaddr_un addr;
    int err;

    if (stale) {
        if (unlink(p->sock_path) != 0) {
            return failed_with(p, "socket_error", "unlink_stale", errno);
        }
        if (hub_logf(&p->core, "stale_socket_removed", " path=%s",
                     p->sock_path) != HUB_OK) {
            return HUB_LOG_FAILED;
        }
    }
    p->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (p->listen_fd < 0) {
        return failed_with(p, "socket_error", "socket", errno);
    }
    err = set_flags(p->listen_fd);
    if (err == 0 && p->listen_fd >= FD_SETSIZE) {
        err = EMFILE;
    }
    if (err != 0) {
        return failed_with(p, "socket_error", "flags", err);
    }
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, p->sock_path, strlen(p->sock_path) + 1);
    if (bind(p->listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        return failed_with(p, "socket_error", "bind", errno);
    }
    p->socket_bound = 1;
    if (listen(p->listen_fd, HUB_MAX_CONNECTIONS) != 0) {
        return failed_with(p, "socket_error", "listen", errno);
    }
    return hub_logf(&p->core, "listening", " socket=%s", p->sock_path);
}

/* ---- connections ---- */

/* end_conn: log how slot ended, then close its descriptor. */
static hub_status end_conn(hub_proc *p, int slot, hub_end_reason reason,
                           int err)
{
    int fd = p->core.conns[slot].fd;
    hub_status st = hub_connection_end(&p->core, slot, reason, err);
    hub_status c = close_fd(p, fd, "connection");

    return st != HUB_OK ? st : c;
}

/*
 * read_conn: read slot's connection until EAGAIN (*idle set), end-of-file,
 * an error, or max_reads reads. *done is set when the connection was
 * ended. Returns a fatal status or HUB_OK.
 */
static hub_status read_conn(hub_proc *p, int slot, int max_reads, int *done,
                            int *idle)
{
    uint8_t buf[READ_CHUNK_BYTES];
    int fd = p->core.conns[slot].fd;
    int i;

    *done = 0;
    *idle = 0;
    for (i = 0; i < max_reads; i++) {
        ssize_t n = read(fd, buf, sizeof buf);
        hub_status st;

        if (n > 0) {
            st = hub_connection_data(&p->core, slot, buf, (size_t)n);
            if (st == HUB_CLOSE_CONNECTION) {
                *done = 1;
                return end_conn(p, slot, HUB_END_REJECTED, 0);
            }
            if (fatal(st)) {
                return st;
            }
            continue;
        }
        if (n == 0) {
            *done = 1;
            return end_conn(p, slot, HUB_END_EOF, 0);
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            *idle = 1;
            return HUB_OK;
        }
        *done = 1;
        return end_conn(p, slot, HUB_END_READ_ERROR, errno);
    }
    return HUB_OK;
}

/* accept_ready: accept queued connections (up to ACCEPTS_PER_WAKE). */
static hub_status accept_ready(hub_proc *p)
{
    int i;

    for (i = 0; i < ACCEPTS_PER_WAKE; i++) {
        int fd = accept(p->listen_fd, NULL, NULL);
        int slot = -1;
        int err;
        hub_status st;

        if (fd < 0) {
            err = errno;
            if (err == EAGAIN || err == EWOULDBLOCK) {
                return HUB_OK;
            }
            if (err == EINTR || err == ECONNABORTED) {
                continue;
            }
            /* EMFILE, ENFILE, ENOBUFS, ENOMEM or worse: stop accepting
             * until the next heartbeat instead of spinning. */
            p->accept_paused = 1;
            p->accept_resume_ns = p->core.next_heartbeat_ns;
            st = log_errno(p, "accept_error", "accept_paused", err);
            return st;
        }
        err = set_flags(fd);
        if (err != 0 || fd >= FD_SETSIZE) {
            hub_status c;

            st = err != 0
                     ? hub_logf(&p->core, "conn_refused",
                                " reason=flags errno=%d unread=unknown", err)
                     : hub_logf(&p->core, "conn_refused",
                                " reason=fd_setsize fd=%d unread=unknown",
                                fd);
            c = close_fd(p, fd, "refused");
            st = st != HUB_OK ? st : c;
            if (fatal(st)) {
                return st;
            }
            continue;
        }
        st = hub_connection_open(&p->core, fd, &slot);
        if (slot < 0) {
            hub_status c = close_fd(p, fd, "refused");

            st = st != HUB_OK ? st : c;
        }
        if (fatal(st)) {
            return st;
        }
    }
    return HUB_OK;
}

/* ---- the loop ---- */

/* wait_once: one pselect wait and the work it finds. */
static hub_status wait_once(hub_proc *p, const sigset_t *wait_mask)
{
    fd_set rd;
    struct timespec ts;
    uint64_t wait_ns = hub_wait_ns(&p->core);
    int maxfd = -1;
    int order[HUB_MAX_CONNECTIONS];
    int listen_ready;
    int clock_err;
    int count;
    int err;
    int i;
    int k;
    int n;

    FD_ZERO(&rd);
    if (!p->accept_paused) {
        FD_SET(p->listen_fd, &rd);
        maxfd = p->listen_fd;
    }
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        if (p->core.conns[i].in_use) {
            FD_SET(p->core.conns[i].fd, &rd);
            if (p->core.conns[i].fd > maxfd) {
                maxfd = p->core.conns[i].fd;
            }
        }
    }
    if (wait_ns > HUB_HEARTBEAT_PERIOD_NS) {
        wait_ns = HUB_HEARTBEAT_PERIOD_NS;
    }
    ts.tv_sec = (time_t)(wait_ns / (uint64_t)NSEC_PER_SEC);
    ts.tv_nsec = (long)(wait_ns % (uint64_t)NSEC_PER_SEC);
    n = pselect(maxfd + 1, &rd, NULL, NULL, &ts, wait_mask);
    err = n < 0 ? errno : 0;
    /* The wait may have lasted seconds: read the time again, so every
     * line and append after it carries when it actually happened. */
    clock_err = set_time(p);
    if (clock_err != 0) {
        return failed_with(p, "clock_error", "monotonic", clock_err);
    }
    if (n < 0) {
        if (err == EINTR) {
            return HUB_OK;   /* a stop signal: the loop checks the flag */
        }
        return failed_with(p, "wait_error", "pselect", err);
    }
    if (stop_pending(p)) {
        return HUB_OK;   /* the shutdown drain reads what is ready */
    }
    listen_ready = !p->accept_paused && FD_ISSET(p->listen_fd, &rd);
    /* Existing connections first, oldest first, including final data
     * before end-of-file. */
    count = by_age(&p->core, order);
    for (k = 0; k < count; k++) {
        int done;
        int idle;
        hub_status st;

        i = order[k];
        if (!p->core.conns[i].in_use || !FD_ISSET(p->core.conns[i].fd, &rd)) {
            continue;
        }
        st = read_conn(p, i, READS_PER_WAKE, &done, &idle);
        if (fatal(st)) {
            return st;
        }
    }
    return listen_ready ? accept_ready(p) : HUB_OK;
}

/*
 * drain: read every connection until end-of-file or EAGAIN, for at most
 * HUB_DRAIN_LIMIT_NS in total, then end the ones still open: their later
 * readings are unknown.
 */
static hub_status drain(hub_proc *p)
{
    int order[HUB_MAX_CONNECTIONS];
    uint64_t deadline;
    int expired = 0;
    hub_status st = HUB_OK;
    int count;
    int i;
    int k;

    if (set_time(p) != 0) {
        expired = 1;   /* no clock: no reading time can be measured */
    }
    deadline = p->core.now_ns + HUB_DRAIN_LIMIT_NS;
    count = by_age(&p->core, order);
    for (k = 0; k < count && !expired && !fatal(st); k++) {
        int done = 0;
        int idle = 0;

        i = order[k];
        /* One chunk per call, so the time limit is checked between. */
        while (p->core.conns[i].in_use && !done && !idle) {
            st = read_conn(p, i, 1, &done, &idle);
            if (fatal(st)) {
                break;
            }
            if (set_time(p) != 0 || p->core.now_ns >= deadline) {
                expired = 1;
                break;
            }
        }
    }
    if (expired) {
        (void)hub_logf(&p->core, "drain_limit", " limit_ns=%" PRIu64,
                       HUB_DRAIN_LIMIT_NS);
    }
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        if (p->core.conns[i].in_use) {
            hub_status e = end_conn(p, i,
                                    fatal(st) ? HUB_END_HUB_FAILED
                                    : expired ? HUB_END_DRAIN_LIMIT
                                              : HUB_END_SHUTDOWN, 0);

            st = fatal(st) ? st : e;
        }
    }
    return st;
}

/* end_all: end every open connection after a fatal error. */
static void end_all(hub_proc *p)
{
    int i;

    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        if (p->core.conns[i].in_use) {
            (void)end_conn(p, i, HUB_END_HUB_FAILED, 0);
        }
    }
}

/* run_loop: serve until a stop signal or a fatal status. */
static hub_status run_loop(hub_proc *p, const sigset_t *wait_mask)
{
    for (;;) {
        hub_status st;
        int err;

        if (stop_pending(p)) {
            return HUB_OK;
        }
        err = set_time(p);
        if (err != 0) {
            return failed_with(p, "clock_error", "monotonic", err);
        }
        if (p->accept_paused && p->core.now_ns >= p->accept_resume_ns) {
            p->accept_paused = 0;
            st = hub_logf(&p->core, "accept_resumed", "");
            if (fatal(st)) {
                return st;
            }
        }
        st = run_timers(p);
        if (fatal(st)) {
            return st;
        }
        st = wait_once(p, wait_mask);
        if (fatal(st)) {
            return st;
        }
    }
}

/*
 * shut_down: stop accepting, drain (after a clean stop) or end every
 * connection (after a failure), close the log, remove the socket and
 * release the lock. Returns the exit status.
 */
static int shut_down(hub_proc *p, hub_status loop_st, int opened)
{
    int failed = fatal(loop_st);
    hub_status st;

    if (!failed && p->listen_fd >= 0) {
        /* Remove the path first, so no new connection can join the
         * queue; then accept what the kernel already queued, so it is
         * drained too. A sender now gets ENOENT and logs a drop. */
        if (p->socket_bound) {
            if (unlink(p->sock_path) != 0) {
                (void)log_errno(p, "socket_error", "unlink", errno);
                failed = 1;
            }
            p->socket_bound = 0;
        }
        st = accept_ready(p);
        failed |= fatal(st);
    } else if (p->listen_fd >= 0) {
        /* No accept after a failure: anything still queued is unknown. */
        (void)hub_logf(&p->core, "listen_closed",
                       " queued_connections=unknown unread=unknown");
    }
    if (p->listen_fd >= 0) {
        failed |= close_fd(p, p->listen_fd, "listen") != HUB_OK;
        p->listen_fd = -1;
    }
    if (!failed) {
        failed = drain(p) != HUB_OK;
    } else {
        end_all(p);
    }
    if (opened) {
        (void)set_time(p);
        failed |= hub_close(&p->core) != HUB_OK;
    }
    if (p->socket_bound) {
        if (unlink(p->sock_path) != 0) {
            (void)log_errno(p, "socket_error", "unlink", errno);
            failed = 1;
        }
        p->socket_bound = 0;
    }
    if (p->lock_fd >= 0) {
        failed |= close_fd(p, p->lock_fd, "lock") != HUB_OK;
        p->lock_fd = -1;
    }
    (void)hub_logf(&p->core, "exit", " status=%d", failed ? 1 : 0);
    return failed ? 1 : 0;
}

/* ---- entry points ---- */

/* hub_run: see hub_linux.h. */
int hub_run(const hub_options *opt, FILE *log)
{
    static hub_proc p;   /* holds the writer's batch buffer */
    struct sigaction ign;
    sigset_t stop_set;
    sigset_t old_mask;
    sigset_t wait_mask;
    hub_status st;
    int stale;
    int rc;
    int err;

    memset(&p, 0, sizeof p);
    p.dir = opt->data_dir;
    p.lock_fd = -1;
    p.listen_fd = -1;
    p.hb_fd = opt->heartbeat_fd;
    p.core.log = log;
    p.core.err = stderr;
    p.core.simulated = opt->simulated != 0;
    capture_linux_env(&p.env);
    (void)set_time(&p);
    if (hub_logf(&p.core, "hub_start", " dir=%s mode=%s", p.dir,
                 p.core.simulated ? "SIMULATED" : "LIVE") != HUB_OK) {
        return 1;
    }
    /* Before anything is opened or changed, so a bad descriptor leaves
     * nothing to undo. */
    rc = check_heartbeat_fd(&p);
    if (rc != 0) {
        (void)hub_logf(&p.core, "exit", " status=%d", rc);
        return rc;
    }

    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    if (sigemptyset(&ign.sa_mask) != 0 ||
        sigaction(SIGPIPE, &ign, NULL) != 0) {
        (void)log_errno(&p, "signal_error", "ignore_sigpipe", errno);
        return 1;
    }
    err = capture_linux_install_stop_handlers();
    if (err != 0) {
        (void)log_errno(&p, "signal_error", "stop_handlers", err);
        return 1;
    }
    /* Block the stop signals before the flag is first checked; pselect
     * unblocks them only while it waits. */
    if (sigemptyset(&stop_set) != 0 || sigaddset(&stop_set, SIGTERM) != 0 ||
        sigaddset(&stop_set, SIGINT) != 0 ||
        sigprocmask(SIG_BLOCK, &stop_set, &old_mask) != 0) {
        (void)log_errno(&p, "signal_error", "block", errno);
        return 1;
    }
    wait_mask = old_mask;
    if (sigdelset(&wait_mask, SIGTERM) != 0 ||
        sigdelset(&wait_mask, SIGINT) != 0) {
        (void)log_errno(&p, "signal_error", "wait_mask", errno);
        rc = 1;
        goto restore;
    }

    if (make_paths(&p) != 0 || take_lock(&p) != 0 || check_mixed(&p) != 0) {
        rc = shut_down(&p, HUB_PROCESS_FAILED, 0);
        goto restore;
    }
    stale = check_socket_path(&p);
    if (stale < 0) {
        rc = shut_down(&p, HUB_PROCESS_FAILED, 0);
        goto restore;
    }
    st = log_boot_id(&p);
    if (st != HUB_OK) {
        rc = shut_down(&p, st, 0);
        goto restore;
    }
    st = open_storage(&p, log);
    if (st != HUB_OK) {
        rc = shut_down(&p, st, st != HUB_STORAGE_FAILED);
        goto restore;
    }
    hub_set_clock(&p.core, mono_clock, &p);
    /* hub_open ends with hub_timers, which logs the first heartbeat line
     * exactly when the clock read is good (storage and text log failures
     * return before here); the pipe gets the matching first message. If
     * hub_open ever does more after that call, re-check this. */
    st = p.core.now_errno == 0 ? send_heartbeat(&p) : HUB_OK;
    if (st == HUB_OK) {
        st = listen_socket(&p, stale);
    }
    if (st == HUB_OK) {
        st = run_loop(&p, &wait_mask);
        if (st == HUB_OK) {
            (void)hub_logf(&p.core, "stopping", " reason=signal");
        }
    }
    rc = shut_down(&p, st, 1);

restore:
    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) != 0) {
        (void)log_errno(&p, "signal_error", "restore", errno);
        rc = 1;
    }
    return rc;
}

/* hub_usage: see hub_linux.h. */
void hub_usage(FILE *out, const char *program)
{
    fprintf(out,
            "usage: %s --data-dir DIR [--simulated] [--heartbeat-fd N]\n"
            "\n"
            "Receive wire v1 readings from the capture processes on\n"
            "DIR/" HUB_SOCKET_NAME " and store them in one shared log in "
            "DIR.\n"
            "\n"
            "  --data-dir DIR  an existing, private folder for the log,\n"
            "                  the socket and the lock. A log already\n"
            "                  there is recovered and continued.\n"
            "  --simulated     accept only SIMULATED readings (and write\n"
            "                  a SIMULATED- log); default LIVE only\n"
            "  --heartbeat-fd N  send a 16-byte heartbeat (contract v1,\n"
            "                  include/ipc/heartbeat.h) on pipe N, 3 or\n"
            "                  more, with every 10 s heartbeat line.\n"
            "                  plant-supervisor adds --heartbeat-fd 3\n"
            "                  for a NAME:hb=hub child; without it none\n"
            "                  is sent. N is set non-blocking. N not\n"
            "                  open, not writable or not a pipe exits 2;\n"
            "                  a heartbeat write failing while running\n"
            "                  exits 1.\n"
            "  --help          show this text\n"
            "\n"
            "Stop with SIGTERM or SIGINT. Exit status: 0 after a clean\n"
            "stop, 1 for any failure, 2 for a usage error or an unusable\n"
            "--heartbeat-fd.\n", program);
}

/*
 * parse_fd: a decimal descriptor number from HUB_HEARTBEAT_FD_MIN to
 * INT_MAX, digits only and no leading zero; -1 if s is anything else.
 */
static int parse_fd(const char *s)
{
    long v = 0;
    size_t i;

    if (s[0] < '1' || s[0] > '9') {
        return -1;
    }
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9' || v > (INT_MAX - (s[i] - '0')) / 10) {
            return -1;
        }
        v = v * 10 + (s[i] - '0');
    }
    return v >= HUB_HEARTBEAT_FD_MIN ? (int)v : -1;
}

/* hub_parse_args: see hub_linux.h. */
hub_args_result hub_parse_args(int argc, char **argv, hub_options *opt,
                               FILE *err)
{
    int i;

    opt->data_dir = NULL;
    opt->simulated = 0;
    opt->heartbeat_fd = -1;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            return HUB_ARGS_HELP;
        }
        if (strcmp(argv[i], "--simulated") == 0) {
            opt->simulated = 1;
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            opt->data_dir = argv[++i];
        } else if (strcmp(argv[i], "--heartbeat-fd") == 0 && i + 1 < argc) {
            if (opt->heartbeat_fd >= 0) {
                fprintf(err, "--heartbeat-fd may be given only once\n");
                return HUB_ARGS_ERROR;
            }
            opt->heartbeat_fd = parse_fd(argv[++i]);
            if (opt->heartbeat_fd < 0) {
                fprintf(err, "--heartbeat-fd must be a decimal descriptor "
                             "number from %d to %d, not '%s'\n",
                        HUB_HEARTBEAT_FD_MIN, INT_MAX, argv[i]);
                return HUB_ARGS_ERROR;
            }
        } else {
            fprintf(err, "unknown or incomplete option: %s\n", argv[i]);
            return HUB_ARGS_ERROR;
        }
    }
    if (opt->data_dir == NULL || opt->data_dir[0] == '\0') {
        fprintf(err, "--data-dir DIR is required\n");
        return HUB_ARGS_ERROR;
    }
    return HUB_ARGS_RUN;
}
