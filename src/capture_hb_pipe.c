/*
 * src/capture_hb_pipe.c: Capture heartbeat sender: wraps the real sink and
 * writes one 16-byte ipc/heartbeat.h message per capture heartbeat to the
 * pipe the supervisor passed with --heartbeat-fd. The write goes through a
 * replaceable function so tests can script failures. Contract:
 * capture_hb_pipe.h.
 */

#define _POSIX_C_SOURCE 200809L

#include "capture_hb_pipe.h"

#include "ipc/heartbeat.h"
#include "sensors/capture_log.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <unistd.h>

/* The capture side of heartbeat contract v1; see capture_hb_pipe.h. */

/* real_write: the write(2) seam used by plant-capture. */
static ssize_t real_write(void *ctx, int fd, const void *buf, size_t len)
{
    (void)ctx;
    return write(fd, buf, len);
}

/* capture_hb_pipe_init: see capture_hb_pipe.h. */
int capture_hb_pipe_init(capture_hb_pipe *hb, const capture_sink *inner,
                         int fd, capture_sensor sensor,
                         const capture_env *env, FILE *log)
{
    unsigned process;

    if (hb == NULL || inner == NULL || inner->emit_sample == NULL ||
        inner->emit_heartbeat == NULL || env == NULL || log == NULL ||
        fd < 0) {
        return EINVAL;
    }
    if (sensor == CAPTURE_SENSOR_LIGHT) {
        process = HEARTBEAT_PROCESS_LIGHT;
    } else if (sensor == CAPTURE_SENSOR_SOIL) {
        process = HEARTBEAT_PROCESS_SOIL;
    } else {
        return EINVAL;
    }
    memset(hb, 0, sizeof *hb);
    hb->inner = *inner;
    hb->fd = fd;
    hb->process = process;
    hb->env = env;
    hb->log = log;
    hb->write_fn = real_write;
    return 0;
}

/* capture_hb_pipe_set_write: see capture_hb_pipe.h. */
void capture_hb_pipe_set_write(capture_hb_pipe *hb, capture_hb_write_fn fn,
                               void *ctx)
{
    hb->write_fn = fn;
    hb->write_ctx = ctx;
}

/* capture_hb_pipe_prepare_fd: see capture_hb_pipe.h. */
int capture_hb_pipe_prepare_fd(int fd)
{
    int flags = fcntl(fd, F_GETFL);

    if (flags < 0) {
        return errno;
    }
    if ((flags & O_ACCMODE) == O_RDONLY) {
        return EINVAL;
    }
    if ((flags & O_NONBLOCK) == 0 &&
        fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return errno;
    }
    return 0;
}

/* capture_hb_pipe_prepare_exit_status: see capture_hb_pipe.h. */
int capture_hb_pipe_prepare_exit_status(int err)
{
    if (err == 0) {
        return 0;
    }
    return err == EBADF || err == EINVAL ? 2 : 1;
}

/* capture_hb_pipe_sink: see capture_hb_pipe.h. */
capture_sink capture_hb_pipe_sink(capture_hb_pipe *hb)
{
    capture_sink s;

    s.emit_sample = capture_hb_pipe_emit_sample;
    s.emit_heartbeat = capture_hb_pipe_emit_heartbeat;
    s.ctx = hb;
    return s;
}

/* capture_hb_pipe_emit_sample: samples pass through unchanged. */
int capture_hb_pipe_emit_sample(void *ctx, const capture_sample *sample)
{
    capture_hb_pipe *hb = ctx;

    if (hb == NULL) {
        return EINVAL;
    }
    return hb->inner.emit_sample(hb->inner.ctx, sample);
}

/*
 * log_pipe_event: one heartbeat_pipe_* line, with the monotonic time read
 * for this heartbeat: mono_ns=<n>, or mono_ns=none and a trailing
 * mono_errno=<e> if that read failed (the capture log's convention; a
 * time is never invented). A failed log write is not returned: the pipe
 * result decides, and the inner sink reports a broken log on its own next
 * write.
 */
static void log_pipe_event(const capture_hb_pipe *hb,
                           const capture_heartbeat *h, const char *event,
                           int64_t mono_ns, int mono_errno, int err,
                           const char *note)
{
    (void)fprintf(hb->log, "%s sensor=%s event=%s tick=%" PRIu64,
                  h->is_simulated ? "SIMULATED" : "LIVE",
                  capture_sensor_name(h->sensor), event, h->tick);
    if (mono_errno == 0) {
        (void)fprintf(hb->log, " mono_ns=%" PRId64, mono_ns);
    } else {
        (void)fprintf(hb->log, " mono_ns=none");
    }
    (void)fprintf(hb->log, " fd=%d errno=%d errno_text=\"%s\" sent=%" PRIu64
                  " skipped_full=%" PRIu64 " note=\"%s\"",
                  hb->fd, err, strerror(err), hb->sent, hb->skipped_full,
                  note);
    if (mono_errno != 0) {
        (void)fprintf(hb->log, " mono_errno=%d", mono_errno);
    }
    (void)fputc('\n', hb->log);
}

/* capture_hb_pipe_emit_heartbeat: see capture_hb_pipe.h. */
int capture_hb_pipe_emit_heartbeat(void *ctx,
                                   const capture_heartbeat *heartbeat)
{
    capture_hb_pipe *hb = ctx;
    uint8_t msg[HEARTBEAT_MESSAGE_BYTES];
    int64_t now_ns = 0;
    uint64_t mono_ns = 0;
    int clock_err;
    ssize_t n;
    int err;

    if (hb == NULL || heartbeat == NULL) {
        return EINVAL;
    }
    err = hb->inner.emit_heartbeat(hb->inner.ctx, heartbeat);
    if (err != 0) {
        return err;
    }
    clock_err = capture_read_clock_ns(hb->env, CAPTURE_CLOCK_MONOTONIC,
                                      &now_ns);
    if (clock_err == 0 && now_ns < 0) {
        clock_err = ERANGE;       /* not a monotonic time; not used */
    }
    if (clock_err == 0) {
        mono_ns = (uint64_t)now_ns;
    } else {
        hb->clock_failures++;     /* the contract's 0: "clock read failed" */
    }
    if (heartbeat_encode(hb->process,
                         heartbeat->state == CAPTURE_STATE_DEGRADED
                             ? HEARTBEAT_STATE_DEGRADED
                             : HEARTBEAT_STATE_OK,
                         mono_ns, msg) != 0) {
        return EINVAL;            /* not reachable: process is checked */
    }
    do {
        n = hb->write_fn(hb->write_ctx, hb->fd, msg, sizeof msg);
    } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)sizeof msg) {
        hb->sent++;
        return 0;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        err = errno;
        hb->skipped_full++;
        log_pipe_event(hb, heartbeat, "heartbeat_pipe_full", now_ns,
                       clock_err, err, "the supervisor is not reading; this heartbeat "
                       "was skipped");
        return 0;
    }
    err = n < 0 ? errno : EIO;    /* a short write breaks the framing */
    if (err == 0) {
        err = EIO;                /* a failed write that set no errno */
    }
    log_pipe_event(hb, heartbeat, "heartbeat_pipe_failed", now_ns, clock_err,
                   err, n < 0 ? "capture stops (exit 1)"
                         : "short write; capture stops (exit 1)");
    return err;
}
