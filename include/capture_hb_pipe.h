#ifndef CAPTURE_HB_PIPE_H
#define CAPTURE_HB_PIPE_H

#include "sensors/capture.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

/*
 * The capture side of heartbeat contract v1 (include/ipc/heartbeat.h),
 * agreed by Michael on PR #32 on 2026-12-03: a capture_sink that wraps
 * the real one (capture_socket or capture_store) and, on every capture
 * heartbeat, also sends one 16-byte message to the supervisor on the
 * --heartbeat-fd descriptor. capture_run is unchanged.
 *
 * On each heartbeat:
 * 1. The inner sink's emit_heartbeat runs first (the text log line, as
 *    before); its failure is returned and nothing is sent.
 * 2. One message: process 1 (light) or 2 (soil); state OK while the
 *    capture state is STARTING or OK, DEGRADED while it is DEGRADED;
 *    mono_ns from the capture clock, 0 if that read fails.
 * 3. One write() of all 16 bytes (below PIPE_BUF, so all or nothing):
 *    - EINTR: retried;
 *    - EAGAIN/EWOULDBLOCK (the supervisor is not reading): an
 *      event=heartbeat_pipe_full line, the message is skipped, and the
 *      capture keeps running (returns 0);
 *    - EPIPE (the supervisor is gone) or any other error, or a short
 *      write: an event=heartbeat_pipe_failed line, and the errno (EIO
 *      for a short write) is returned, so capture_run ends with
 *      CAPTURE_EXIT_SINK_FAILED and the process exits 1.
 *    The process must ignore SIGPIPE (plant-capture does), or EPIPE
 *    would kill it instead.
 * Samples go to the inner sink unchanged.
 *
 * Log lines use the capture log's form: "<LIVE|SIMULATED> sensor=<name>
 * event=heartbeat_pipe_full|heartbeat_pipe_failed tick=<n> mono_ns=<n>
 * ...". mono_ns is the time read for that heartbeat; if the read failed
 * it is "none" and the line ends with mono_errno=<e> (as in the capture
 * log), never an invented time.
 */

/* The write seam: write(2) in plant-capture, a script in the tests. */
typedef ssize_t (*capture_hb_write_fn)(void *ctx, int fd, const void *buf,
                                       size_t len);

typedef struct {
    capture_sink inner;
    int fd;
    unsigned process;              /* HEARTBEAT_PROCESS_LIGHT or _SOIL */
    const capture_env *env;        /* for the monotonic clock */
    FILE *log;
    capture_hb_write_fn write_fn;
    void *write_ctx;
    uint64_t sent;                 /* messages written */
    uint64_t skipped_full;         /* EAGAIN: skipped */
    uint64_t clock_failures;       /* sent with mono_ns 0 */
} capture_hb_pipe;

/*
 * capture_hb_pipe_init: wrap inner for sensor, sending on fd. env must
 * outlive the wrapper. Uses write(2) unless capture_hb_pipe_set_write is
 * called. Returns 0, or EINVAL for a NULL pointer, an incomplete inner
 * sink, fd < 0 or an unknown sensor (*hb is then untouched).
 */
int capture_hb_pipe_init(capture_hb_pipe *hb, const capture_sink *inner,
                         int fd, capture_sensor sensor,
                         const capture_env *env, FILE *log);

/* capture_hb_pipe_set_write: replace the write seam (tests). */
void capture_hb_pipe_set_write(capture_hb_pipe *hb, capture_hb_write_fn fn,
                               void *ctx);

/*
 * capture_hb_pipe_prepare_fd: check that fd is open for writing and set
 * O_NONBLOCK on it (the supervisor already sets it; a hand-made fd may
 * not have it, and a blocking write would stall capture). Returns 0, or
 * the errno: EBADF if fd is not open, EINVAL if it is read-only, or that
 * of a failed fcntl.
 */
int capture_hb_pipe_prepare_fd(int fd);

/*
 * capture_hb_pipe_prepare_exit_status: plant-capture's exit status for a
 * capture_hb_pipe_prepare_fd result. 0 for 0; 2 (a configuration error,
 * like a usage error) for an invalid descriptor: EBADF (not open) or
 * EINVAL (not open for writing); 1 for any other errno (a failed system
 * call on a valid descriptor). Heartbeat pipe failures while running are
 * not configuration errors: they end the run with exit 1.
 */
int capture_hb_pipe_prepare_exit_status(int err);

/* capture_hb_pipe_sink: the capture_sink that routes through hb. */
capture_sink capture_hb_pipe_sink(capture_hb_pipe *hb);

/* The two sink callbacks (ctx is the capture_hb_pipe). */
int capture_hb_pipe_emit_sample(void *ctx, const capture_sample *sample);
int capture_hb_pipe_emit_heartbeat(void *ctx,
                                   const capture_heartbeat *heartbeat);

#endif
