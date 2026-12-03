#define _POSIX_C_SOURCE 200809L

#include "capture_socket.h"
#include "capture_socket_sys.h"

#include "ipc/wire.h"
#include "sensors/capture_log.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * The capture socket sink. See capture_socket.h for the behavior; this
 * file follows it rule by rule. Wire encoding is the shared module's
 * (wire_encode_sample); nothing here builds message bytes itself.
 */

#define BOOT_ID_PATH "/proc/sys/kernel/random/boot_id"
#define BOOT_ID_CAP 64
#define EVENT_CAP 8          /* per emission: at most 5 are ever needed */
#define FIELDS_CAP 320

/* MSG_NOSIGNAL is POSIX 2008 but missing on macOS; SIGPIPE is ignored by
 * the program anyway. */
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

/* ---- the real syscall table ---- */

/*
 * real_set_flags: O_NONBLOCK and FD_CLOEXEC, and SO_NOSIGPIPE where it
 * exists (macOS, which lacks MSG_NOSIGNAL); 0, or -1 with errno set.
 */
static int real_set_flags(int fd)
{
    int fl = fcntl(fd, F_GETFL);

    if (fl == -1 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) == -1) {
        return -1;
    }
    fl = fcntl(fd, F_GETFD);
    if (fl == -1 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) == -1) {
        return -1;
    }
#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
    {
        int on = 1;

        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) != 0) {
            return -1;
        }
    }
#endif
    return 0;
}

const capture_socket_sys capture_socket_real_sys = {
    socket, real_set_flags, setsockopt, getsockopt, connect, send, close
};

/* ---- text log lines ---- */

/* label: the prefix every line starts with. */
static const char *label(const capture_socket *cs)
{
    return cs->simulated ? "SIMULATED" : "LIVE";
}

/* now_mono: the monotonic time for a line; 0 or the read's errno. */
static int now_mono(const capture_socket *cs, int64_t *ns)
{
    *ns = 0;
    return capture_read_clock_ns(cs->env, CAPTURE_CLOCK_MONOTONIC, ns);
}

/*
 * write_line: "<label> sensor=<s> event=<event> transport=hub-socket
 * mono_ns=<ns>" (or mono_ns=none), the fields, then mono_errno=<n> when
 * the clock read failed, as capture_log does. Returns 0, or EIO after
 * marking the text log failed.
 */
static int write_line(capture_socket *cs, FILE *out, const char *event,
                      int64_t mono_ns, int mono_errno, const char *fields)
{
    fprintf(out, "%s sensor=%s event=%s transport=hub-socket", label(cs),
            capture_sensor_name(cs->sensor), event);
    if (mono_errno == 0) {
        fprintf(out, " mono_ns=%" PRId64, mono_ns);
    } else {
        fputs(" mono_ns=none", out);
    }
    fputs(fields, out);
    if (mono_errno != 0) {
        fprintf(out, " mono_errno=%d", mono_errno);
    }
    fputc('\n', out);
    if (fflush(out) != 0 || ferror(out)) {
        if (out == cs->log) {
            cs->log_failed = 1;
        }
        return EIO;
    }
    return 0;
}

/* log_now: write_line with the time read now. */
static int log_now(capture_socket *cs, const char *event, const char *fields)
{
    int64_t ns;
    int err = now_mono(cs, &ns);

    return write_line(cs, cs->log, event, ns, err, fields);
}

/* ---- events met while sending, written after the send ---- */

typedef struct {
    const char *event;
    int64_t mono_ns;
    int mono_errno;
    char fields[FIELDS_CAP];
} sink_event;

typedef struct {
    sink_event ev[EVENT_CAP];
    size_t n;
} event_list;

/*
 * add_event: record one event with the time it happened. Fields are cut
 * at FIELDS_CAP, never overflowed. The list cannot fill (see EVENT_CAP);
 * if it ever did, the event would be skipped, not written out of bounds.
 */
static void add_event(const capture_socket *cs, event_list *list,
                      const char *event, const char *fmt, ...)
{
    sink_event *e;
    va_list ap;

    if (list->n >= EVENT_CAP) {
        return;
    }
    e = &list->ev[list->n++];
    e->event = event;
    e->mono_errno = now_mono(cs, &e->mono_ns);
    va_start(ap, fmt);
    (void)vsnprintf(e->fields, sizeof e->fields, fmt, ap);
    va_end(ap);
}

/* write_events: every recorded event, in order; 0 or EIO. */
static int write_events(capture_socket *cs, const event_list *list)
{
    int rc = 0;
    size_t i;

    for (i = 0; i < list->n; i++) {
        const sink_event *e = &list->ev[i];

        if (write_line(cs, cs->log, e->event, e->mono_ns, e->mono_errno,
                       e->fields) != 0) {
            rc = EIO;
        }
    }
    return rc;
}

/* ---- connection ---- */

/* close_fd: close fd through the table; 0 or its errno (never retried:
 * on Linux the descriptor is released even when close fails). */
static int close_fd(const capture_socket *cs, int fd)
{
    return cs->sys->close(fd) != 0 ? errno : 0;
}

/*
 * disconnect: close the connection and record a hub_disconnect event with
 * why (and the send errno, if a send failed). Returns close()'s errno.
 */
static int disconnect(capture_socket *cs, event_list *list,
                      const char *reason, int send_errno)
{
    char send_part[160] = "";
    char close_part[32] = "";
    int close_err = close_fd(cs, cs->fd);

    cs->fd = -1;
    if (send_errno != 0) {
        (void)snprintf(send_part, sizeof send_part,
                       " op=send errno=%d errno_text=\"%s\"", send_errno,
                       strerror(send_errno));
    }
    if (close_err != 0) {
        (void)snprintf(close_part, sizeof close_part, " close_errno=%d",
                       close_err);
    }
    add_event(cs, list, "hub_disconnect", " reason=%s%s%s", reason,
              send_part, close_part);
    return close_err;
}

/* incomplete: a non-blocking connect() result that has not connected. */
static int incomplete(int err)
{
    return err == EINPROGRESS || err == EALREADY || err == EAGAIN ||
           err == EWOULDBLOCK || err == EINTR;
}

/* A failed connection attempt: why, which call, and its errno. */
typedef struct {
    const char *reason;   /* connect_failed or connect_incomplete */
    const char *op;
    int err;
    int close_err;        /* closing the unconnected descriptor */
} connect_failure;

/*
 * try_connect: ONE connection attempt. On success cs->fd is the confirmed
 * connection and a hub_connect event is recorded; returns 1. Otherwise
 * the descriptor (if any) is closed at once, *why says what failed, and
 * returns 0. An incomplete connect is never kept and never waited for.
 */
static int try_connect(capture_socket *cs, event_list *list,
                       const char *attempt, connect_failure *why)
{
    const capture_socket_sys *sys = cs->sys;
    char set_part[32] = "";
    char actual_part[48];
    int actual = 0;
    socklen_t actual_len = sizeof actual;
    int fd;

    memset(why, 0, sizeof *why);
    why->reason = "connect_failed";
    fd = sys->socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        why->op = "socket";
        why->err = errno;
        cs->counts.connect_failures++;
        return 0;
    }
    if (sys->set_flags(fd) != 0) {
        why->op = "set_flags";
        why->err = errno;
        goto fail_close;
    }
    if (cs->sndbuf_request_bytes > 0 &&
        sys->setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &cs->sndbuf_request_bytes,
                        sizeof cs->sndbuf_request_bytes) != 0) {
        /* Logged on the connect line; the kernel default is used. */
        (void)snprintf(set_part, sizeof set_part, " sndbuf_set_errno=%d",
                       errno);
    }
    if (sys->connect(fd, (const struct sockaddr *)&cs->addr,
                     sizeof cs->addr) != 0) {
        why->op = "connect";
        why->err = errno;
        if (incomplete(why->err)) {
            why->reason = "connect_incomplete";
        }
        goto fail_close;
    }
    if (sys->getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &actual, &actual_len) ==
        0) {
        (void)snprintf(actual_part, sizeof actual_part,
                       " sndbuf_actual=%d", actual);
    } else {
        (void)snprintf(actual_part, sizeof actual_part,
                       " sndbuf_actual=none sndbuf_errno=%d", errno);
    }
    cs->fd = fd;
    cs->counts.connects++;
    add_event(cs, list, "hub_connect", " attempt=%s sndbuf_requested=%d%s%s",
              attempt, cs->sndbuf_request_bytes, set_part, actual_part);
    return 1;

fail_close:
    why->close_err = close_fd(cs, fd);
    cs->counts.connect_failures++;
    return 0;
}

/* resend_allowed: send() errors that mean nothing was queued and the
 * connection is gone, so one reconnect-and-resend is allowed. */
static int resend_allowed(int err)
{
    return err == EPIPE || err == ECONNRESET || err == ENOTCONN;
}

/* ---- public ---- */

/* read_boot_id: the boot ID into id, or 0 and *err set. */
static int read_boot_id(char id[BOOT_ID_CAP], int *err)
{
    ssize_t n;
    size_t i;
    int fd = open(BOOT_ID_PATH, O_RDONLY | O_CLOEXEC);

    *err = 0;
    if (fd < 0) {
        *err = errno;
        return 0;
    }
    do {
        n = read(fd, id, BOOT_ID_CAP - 1);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        *err = errno;
    }
    if (close(fd) != 0 && *err == 0) {
        *err = errno;
    }
    if (*err != 0 || n <= 0) {
        *err = *err != 0 ? *err : EIO;
        return 0;
    }
    id[n] = '\0';
    for (i = 0; id[i] != '\0'; i++) {
        if (id[i] == '\n') {
            id[i] = '\0';
            break;
        }
        if (!((id[i] >= '0' && id[i] <= '9') ||
              (id[i] >= 'a' && id[i] <= 'f') || id[i] == '-')) {
            *err = EINVAL;
            return 0;
        }
    }
    return 1;
}

/* capture_socket_open_sys: see capture_socket_sys.h. */
int capture_socket_open_sys(capture_socket *cs, FILE *log, const char *path,
                            const capture_config *cfg,
                            const capture_env *env, int sndbuf_request_bytes,
                            const capture_socket_sys *sys)
{
    char fields[FIELDS_CAP + 128];
    char boot_id[BOOT_ID_CAP];
    int boot_err;
    size_t len;

    if (cs == NULL || log == NULL || path == NULL || path[0] == '\0' ||
        cfg == NULL || env == NULL || sndbuf_request_bytes < 0 ||
        sys == NULL) {
        return EINVAL;
    }
    memset(cs, 0, sizeof *cs);
    cs->log = log;
    cs->err = stderr;
    cs->env = env;
    cs->sys = sys;
    cs->sensor = cfg->sensor;
    cs->simulated = env->is_simulated != 0;
    cs->fd = -1;
    cs->sndbuf_request_bytes = sndbuf_request_bytes;

    len = strlen(path);
    if (len >= sizeof cs->addr.sun_path) {
        (void)snprintf(fields, sizeof fields, " reason=path_too_long "
                       "path_bytes=%zu max_bytes=%zu", len,
                       sizeof cs->addr.sun_path - 1);
        (void)log_now(cs, "hub_sink_error", fields);
        return ENAMETOOLONG;
    }
    cs->addr.sun_family = AF_UNIX;
    memcpy(cs->addr.sun_path, path, len + 1);

    if (read_boot_id(boot_id, &boot_err)) {
        (void)snprintf(fields, sizeof fields, " path=%s pid=%ld boot_id=%s "
                       "sndbuf_request=%d", path, (long)getpid(), boot_id,
                       sndbuf_request_bytes);
    } else {
        (void)snprintf(fields, sizeof fields, " path=%s pid=%ld boot_id=none "
                       "boot_id_errno=%d sndbuf_request=%d", path,
                       (long)getpid(), boot_err, sndbuf_request_bytes);
    }
    if (log_now(cs, "hub_sink_open", fields) != 0) {
        return EIO;
    }
    cs->is_open = 1;
    return 0;
}

/* capture_socket_open: see capture_socket.h. */
int capture_socket_open(capture_socket *cs, FILE *log, const char *path,
                        const capture_config *cfg, const capture_env *env,
                        int sndbuf_request_bytes)
{
    return capture_socket_open_sys(cs, log, path, cfg, env,
                                   sndbuf_request_bytes,
                                   &capture_socket_real_sys);
}

/*
 * send_reading: the per-reading bound from capture_socket.h. Counts the
 * reading as socket_accepted or dropped (exactly one), records the
 * transport events, and returns the drop reason (NULL when accepted)
 * with the details for the drop line in drop_fields.
 */
static const char *send_reading(capture_socket *cs, const uint8_t *msg,
                                event_list *list, char *drop_fields,
                                size_t drop_cap)
{
    const char *attempt = "initial";
    const char *reason = NULL;
    connect_failure why;
    int reconnected = 0;
    ssize_t sent = -1;
    int err = 0;

    if (cs->fd < 0 && !try_connect(cs, list, attempt, &why)) {
        goto connect_dropped;
    }
    for (;;) {   /* at most two passes: the send and one resend */
        sent = cs->sys->send(cs->fd, msg, WIRE_MESSAGE_SIZE_BYTES,
                             SEND_FLAGS);
        err = sent < 0 ? errno : 0;
        if (sent == (ssize_t)WIRE_MESSAGE_SIZE_BYTES) {
            cs->counts.socket_accepted++;
            return NULL;
        }
        if (sent >= 0) {
            reason = "partial_send";       /* never sent again */
            (void)disconnect(cs, list, reason, 0);
        } else if (err == EAGAIN || err == EWOULDBLOCK) {
            reason = "socket_full";        /* nothing queued; keep it */
        } else if (err == EINTR) {
            reason = "send_interrupted";   /* nothing queued; keep it */
        } else if (resend_allowed(err) && !reconnected) {
            (void)disconnect(cs, list, "send_failed", err);
            reconnected = 1;
            attempt = "reconnect";
            cs->counts.resends++;
            if (!try_connect(cs, list, attempt, &why)) {
                goto connect_dropped;
            }
            continue;
        } else {
            reason = resend_allowed(err) ? "disconnected" : "send_failed";
            (void)disconnect(cs, list, "send_failed", err);
        }
        break;
    }
    cs->counts.dropped++;
    if (err != 0) {
        (void)snprintf(drop_fields, drop_cap, " reason=%s attempt=%s op=send "
                       "errno=%d errno_text=\"%s\"", reason, attempt, err,
                       strerror(err));
    } else {
        (void)snprintf(drop_fields, drop_cap, " reason=%s attempt=%s op=send "
                       "errno=0 sent_bytes=%zd", reason, attempt, sent);
    }
    return reason;

connect_dropped:
    cs->counts.dropped++;
    if (why.close_err != 0) {
        (void)snprintf(drop_fields, drop_cap, " reason=%s attempt=%s op=%s "
                       "errno=%d errno_text=\"%s\" close_errno=%d",
                       why.reason, attempt, why.op, why.err,
                       strerror(why.err), why.close_err);
    } else {
        (void)snprintf(drop_fields, drop_cap, " reason=%s attempt=%s op=%s "
                       "errno=%d errno_text=\"%s\"", why.reason, attempt,
                       why.op, why.err, strerror(why.err));
    }
    return why.reason;
}

/*
 * capture_socket_emit_sample: count, encode and send the reading (see
 * send_reading), and only then write the sample line, the transport
 * events and any drop line. Only a text log failure is returned (EIO).
 */
int capture_socket_emit_sample(void *ctx, const capture_sample *sample)
{
    capture_socket *cs = ctx;
    uint8_t msg[WIRE_MESSAGE_SIZE_BYTES];
    char drop_fields[FIELDS_CAP];
    event_list list;
    const char *reason;
    int rc = 0;

    if (cs == NULL || sample == NULL || !cs->is_open) {
        return EINVAL;
    }
    list.n = 0;
    cs->counts.sampled++;
    if (wire_encode_sample(sample, msg) != WIRE_OK) {
        cs->counts.dropped++;
        reason = "encode_failed";
        (void)snprintf(drop_fields, sizeof drop_fields, " reason=%s "
                       "attempt=none op=encode errno=0", reason);
    } else {
        reason = send_reading(cs, msg, &list, drop_fields,
                              sizeof drop_fields);
    }
    if (reason != NULL) {
        char fields[FIELDS_CAP + 32];

        (void)snprintf(fields, sizeof fields, " source_sequence=%" PRIu32
                       "%s", sample->sequence, drop_fields);
        add_event(cs, &list, "hub_drop", "%s", fields);
    }

    /* The text log, only after the send (design M2). */
    if (capture_log_sample(cs->log, sample) != 0) {
        cs->log_failed = 1;
        rc = EIO;
    }
    if (write_events(cs, &list) != 0) {
        rc = EIO;
    }
    return cs->log_failed ? EIO : rc;
}

/* counts_fields: the counters for a hub_counts line. */
static void counts_fields(const capture_socket *cs, const char *why,
                          char *out, size_t cap)
{
    (void)snprintf(out, cap, " reason=%s sampled=%" PRIu64
                   " socket_accepted=%" PRIu64 " dropped=%" PRIu64
                   " connected=%d connects=%" PRIu64
                   " connect_failures=%" PRIu64 " resends=%" PRIu64, why,
                   cs->counts.sampled, cs->counts.socket_accepted,
                   cs->counts.dropped, cs->fd >= 0, cs->counts.connects,
                   cs->counts.connect_failures, cs->counts.resends);
}

/*
 * capture_socket_emit_heartbeat: the heartbeat line (with a monotonic time
 * read for it, or mono_ns=none), then the counters line when one is due.
 * The first heartbeat schedules the first counters line one period later.
 */
int capture_socket_emit_heartbeat(void *ctx,
                                  const capture_heartbeat *heartbeat)
{
    capture_socket *cs = ctx;
    char fields[FIELDS_CAP];
    int64_t ns = 0;
    int clock_err;

    if (cs == NULL || heartbeat == NULL || !cs->is_open) {
        return EINVAL;
    }
    clock_err = now_mono(cs, &ns);
    if (capture_log_heartbeat(cs->log, heartbeat, ns, clock_err) != 0) {
        cs->log_failed = 1;
        return EIO;
    }
    if (clock_err != 0) {
        return 0;   /* no time: nothing can be due */
    }
    if (!cs->counts_scheduled) {
        cs->next_counts_ns = ns + CAPTURE_SOCKET_COUNTS_PERIOD_NS;
        cs->counts_scheduled = 1;
        return 0;
    }
    if (ns < cs->next_counts_ns) {
        return 0;
    }
    cs->next_counts_ns += CAPTURE_SOCKET_COUNTS_PERIOD_NS;
    if (cs->next_counts_ns <= ns) {
        cs->next_counts_ns = ns + CAPTURE_SOCKET_COUNTS_PERIOD_NS;
    }
    counts_fields(cs, "periodic", fields, sizeof fields);
    return write_line(cs, cs->log, "hub_counts", ns, clock_err, fields);
}

/* capture_socket_close: see capture_socket.h. */
int capture_socket_close(capture_socket *cs)
{
    char fields[FIELDS_CAP];
    event_list list;
    int64_t ns;
    int clock_err;
    int close_err = 0;

    if (cs == NULL || !cs->is_open) {
        return EINVAL;
    }
    list.n = 0;
    if (cs->fd >= 0) {
        close_err = disconnect(cs, &list, "shutdown", 0);
    }
    (void)write_events(cs, &list);
    clock_err = now_mono(cs, &ns);
    counts_fields(cs, "close", fields, sizeof fields);
    (void)write_line(cs, cs->log, "hub_counts", ns, clock_err, fields);
    if (cs->log_failed && cs->err != NULL) {
        /* The text log is broken: keep the final counts somewhere. */
        (void)write_line(cs, cs->err, "hub_counts", ns, clock_err, fields);
    }
    cs->is_open = 0;
    if (close_err != 0) {
        return close_err;
    }
    return cs->log_failed ? EIO : 0;
}
