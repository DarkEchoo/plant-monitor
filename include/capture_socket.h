#ifndef CAPTURE_SOCKET_H
#define CAPTURE_SOCKET_H

#include "sensors/capture.h"

#include <stdint.h>
#include <stdio.h>
#include <sys/un.h>

/*
 * capture_socket: a capture_sink that sends each sample to the hub as one
 * wire v1 message (ipc/wire.h, wire_encode_sample) over a Unix-domain
 * SOCK_STREAM socket, and writes the text log (sensors/capture_log.h).
 * See "Hub and IPC" in docs/design.md (Socket and messages, Capture
 * behavior, Processing stages); the design is the authority.
 *
 * Order (agreed, design M2): the message is sent BEFORE the sample's text
 * line is written. A reading can therefore reach the hub even if the
 * local log write then fails, and a successful send proves only that the
 * kernel queued the bytes (socket-accepted), never that the hub stored
 * them. There are no acknowledgements.
 *
 * Per-reading bound. For each sample, at most:
 *   1. one initial connection attempt, only if there is no connection;
 *   2. one send;
 *   3. one reconnect-and-resend, only if that send returned -1 with
 *      EPIPE, ECONNRESET or ENOTCONN (nothing was queued).
 * So at most two connection attempts and two sends per reading. There is
 * no loop, no wait and no queue of unsent readings. Everything else
 * drops the reading, logs it and keeps running:
 *   - connect_failed: socket(), the descriptor flags, or connect() failed
 *     (for example ENOENT or ECONNREFUSED: no hub);
 *   - connect_incomplete: the non-blocking connect() did not complete at
 *     once (EINPROGRESS, EALREADY, EINTR, or the AF_UNIX EAGAIN for a
 *     full listen backlog). The descriptor is CLOSED, never kept: nothing
 *     is ever sent on an unconfirmed connection, and there is no wait for
 *     it. The next reading tries a fresh connection;
 *   - socket_full: send() returned -1 with EAGAIN/EWOULDBLOCK. Nothing
 *     was queued, and the connection is kept;
 *   - send_interrupted: send() returned -1 with EINTR. Nothing was
 *     queued, and the connection is kept;
 *   - partial_send: send() queued fewer than 48 bytes. The connection is
 *     closed (the hub discards the incomplete message), and the reading
 *     is not sent again;
 *   - disconnected: EPIPE/ECONNRESET/ENOTCONN again after the one
 *     reconnect-and-resend;
 *   - send_failed: any other send() error. The connection is closed;
 *   - encode_failed: wire_encode_sample failed (not expected).
 *
 * Sender-side guarantee, and no more. The sink never sends a reading
 * again once any of its bytes were queued (a full or partial send), and
 * resends only after a send that queued nothing. So the sender itself
 * introduces no duplicate message. That is not an end-to-end exactly-once
 * claim: there are no acknowledgements, a socket-accepted reading can
 * still be lost before it is stored (design "Where readings wait"), and
 * the hub, recovery and analysis are responsible for their own stages.
 *
 * Counters (design "Processing stages"): sampled, socket_accepted and
 * dropped. Each emission counts the sample as sampled, then exactly one of
 * socket_accepted or dropped, all BEFORE any text log line is written. So
 * sampled == socket_accepted + dropped after every emission that returned
 * (0 or an errno), even when the text log write then failed. The counters
 * are logged every CAPTURE_SOCKET_COUNTS_PERIOD_NS (checked at each
 * heartbeat) and at close.
 *
 * Text log. Every line starts LIVE or SIMULATED. The sink's own lines are
 * "<label> sensor=<s> event=<event> transport=hub-socket mono_ns=<ns>",
 * then fields, with mono_ns=none and mono_errno=<n> at the end when the
 * clock read failed (as in capture_log). Transport events met while
 * sending (hub_connect, hub_disconnect, hub_drop) are timed when they
 * happen but written only after the send and the sample line. A failed
 * text log write is fatal: the emission returns EIO, so capture_run stops
 * with CAPTURE_EXIT_SINK_FAILED, and the program exits nonzero. A failed
 * send is never fatal. Once the text log has failed, capture_socket_close
 * repeats its counters line on stderr, so the counts are not lost.
 *
 * Socket options. Every socket is non-blocking and close-on-exec. SIGPIPE
 * is avoided with MSG_NOSIGNAL where it exists, else with SO_NOSIGPIPE
 * where that exists, and the program also ignores SIGPIPE. The
 * SO_NOSIGPIPE branch is for macOS only: on Linux it is excluded by the
 * preprocessor, so it has not been compiled or tested on Jesse's desktop,
 * and nobody has built it on macOS yet.
 *
 * When sndbuf_request_bytes > 0, SO_SNDBUF is requested before
 * connecting; the requested and the actual (getsockopt) sizes are logged
 * on every connect. A failed setsockopt is logged and the kernel default
 * is used. A socket path that does not fit in sun_path (with its ending
 * zero byte) is refused at open.
 */

/*
 * The production SO_SNDBUF request. The intent is a small send queue, so
 * that while the hub is stalled the sender starts logging socket_full
 * drops after fewer readings. Observed on Jesse's x86-64 desktop only (Linux
 * 7.0, a never-read AF_UNIX stream, 48-byte sends): the kernel reported
 * 8192 bytes and accepted 11 sends, against 278 with the default 212992.
 * That is an observation, not a guaranteed bound on lost or unknown
 * readings: the kernel's accounting can differ by platform and version,
 * and readings also wait in hub memory and unsynchronized writes (design
 * "Where readings wait"). Measured on the Pi 3 B+ too (aarch64, Linux
 * 6.18.50): the same 8192 bytes and 11 sends (design "Socket and messages").
 */
#define CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES 4096

/* The counters line period, checked at each heartbeat. */
#define CAPTURE_SOCKET_COUNTS_PERIOD_NS INT64_C(60000000000)   /* 60 s */

struct capture_socket_sys;   /* the syscall seam: src/capture_socket_sys.h */

typedef struct {
    uint64_t sampled;            /* emissions (each has a source sequence) */
    uint64_t socket_accepted;    /* send() returned 48 */
    uint64_t dropped;            /* never socket-accepted; logged */
    uint64_t connects;           /* connections confirmed */
    uint64_t connect_failures;   /* attempts that failed or were incomplete */
    uint64_t resends;            /* reconnect-and-resend attempts */
} capture_socket_counts;

typedef struct {
    FILE *log;                       /* the text log */
    FILE *err;                       /* stderr: the close-time counters are
                                        repeated here once the text log has
                                        failed (tests may replace it) */
    const capture_env *env;         /* the monotonic clock for line times */
    const struct capture_socket_sys *sys;
    capture_sensor sensor;
    int simulated;
    struct sockaddr_un addr;         /* the hub socket */
    int fd;                          /* -1 while not connected */
    int sndbuf_request_bytes;        /* 0: leave the kernel default */
    capture_socket_counts counts;
    int64_t next_counts_ns;
    int counts_scheduled;            /* next_counts_ns is set */
    int log_failed;                  /* a text log write has failed */
    int is_open;
} capture_socket;

/*
 * capture_socket_open: check path, log the sink's start (path, PID, boot
 * ID, SO_SNDBUF request) and leave the sink disconnected: it connects when
 * it has a reading to send. log and env must outlive the sink. Returns 0,
 * ENAMETOOLONG (path does not fit in sun_path), EINVAL (a NULL or empty
 * argument, or a negative sndbuf_request_bytes), or EIO (the text log
 * failed). Every failure but EINVAL is logged.
 */
int capture_socket_open(capture_socket *cs, FILE *log, const char *path,
                        const capture_config *cfg, const capture_env *env,
                        int sndbuf_request_bytes);

/* capture_sink callbacks; ctx is the capture_socket. */
int capture_socket_emit_sample(void *ctx, const capture_sample *sample);
int capture_socket_emit_heartbeat(void *ctx,
                                  const capture_heartbeat *heartbeat);

/*
 * capture_socket_close: close any connection and log the final counters
 * (repeated on stderr if the text log has failed). Returns 0, the errno of
 * a failed close(), or EIO when the text log failed at any time.
 */
int capture_socket_close(capture_socket *cs);

#endif
