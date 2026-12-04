#ifndef HUB_HUB_LINUX_H
#define HUB_HUB_LINUX_H

#include <stdio.h>

/*
 * The plant-hub process around the hub core (hub/hub.h): the data
 * folder, the Unix-domain socket, the event loop, signals and shutdown.
 * See "Hub behavior" and "Planned shutdown" in docs/design.md.
 *
 * Startup, in this order:
 * 0. With --heartbeat-fd N, check N before anything else is opened or
 *    changed: it must be open, writable and a pipe (FIFO). If not, log
 *    heartbeat_fd_invalid (reason=not_open, not_writable or not_pipe)
 *    and return 2, a configuration error the supervisor never restarts.
 *    A system call failing on a valid descriptor returns 1. N is then
 *    set non-blocking (the supervisor already does; a hand-made pipe may
 *    not be).
 * 1. Ignore SIGPIPE; install the SIGTERM/SIGINT stop handlers
 *    (capture_linux) and block both, so a stop can only arrive inside
 *    pselect and is never missed just before the wait.
 * 2. Refuse a socket path that does not fit in sun_path.
 * 3. Take a non-blocking flock on DIR/hub.lock (close-on-exec, never
 *    deleted); if another hub holds it, log lock_busy and exit.
 * 4. Refuse the folder if it holds a .log file of the other mode
 *    (SIMULATED- prefix or not), before anything changes a file.
 * 5. Refuse DIR/hub.sock if it exists and is not a socket.
 * 6. Log the boot ID (or the error), open the shared log and write and
 *    sync START (hub_open). An existing log is recovered first and
 *    numbering continues after it; a log recovery refuses is left as it
 *    was and the hub exits.
 * 7. Remove a stale DIR/hub.sock socket, then bind and listen.
 *
 * Loop: wait in pselect for the listening socket, the connections, the
 * next heartbeat or the next flush. Existing connections are read before
 * new ones are accepted. All descriptors are non-blocking, close-on-exec
 * and below FD_SETSIZE. A failed accept for lack of descriptors or
 * memory pauses accepting until the next heartbeat.
 *
 * Stop (SIGTERM or SIGINT, also when still pending after a wait that
 * found data): remove the socket path, accept connections already
 * queued, close the listening socket, read every connection (oldest
 * first) until end-of-file or EAGAIN for at most HUB_DRAIN_LIMIT_NS in
 * total, flush and close the log, release the lock.
 *
 * Heartbeats to plant-supervisor (contract v1, ipc/heartbeat.h; used
 * only with --heartbeat-fd): right after each text log heartbeat line
 * (the first one once START is synced, then every
 * HUB_HEARTBEAT_PERIOD_NS), one 16-byte message, process 3 (hub), state
 * OK, mono_ns the time on that line, encoded with heartbeat_encode and
 * sent with one write():
 *   - EINTR: retried;
 *   - EAGAIN (the supervisor is not reading): heartbeat_pipe_full is
 *     logged and that heartbeat is skipped; the hub keeps running;
 *   - EPIPE (the supervisor is gone), any other error, or a short write:
 *     heartbeat_pipe_failed is logged and the hub stops as for any fatal
 *     error below (exit status 1).
 * The hub is single-threaded, so a heartbeat waits for whatever the loop
 * is doing. A storage write or fdatasync that blocks for long enough gets
 * the hub found hung and killed, which can lose up to 59 s of buffered
 * readings without a line naming them: see "Hub heartbeats and a slow
 * disk" in docs/design.md.
 *
 * Fatal errors (storage, text log, clock, pselect): close every
 * connection (later readings unknown), still flush and close the log if
 * it is healthy, remove the socket, release the lock, exit status 1.
 */

#define HUB_SOCKET_NAME "hub.sock"
#define HUB_LOCK_NAME "hub.lock"
#define HUB_HEARTBEAT_FD_MIN 3    /* 0-2 are stdin, stdout and stderr */

typedef struct {
    const char *data_dir;
    int simulated;
    int heartbeat_fd;   /* --heartbeat-fd N, or -1: send no heartbeats */
} hub_options;

/* What hub_parse_args found. */
typedef enum {
    HUB_ARGS_RUN = 0,
    HUB_ARGS_HELP,
    HUB_ARGS_ERROR    /* the reason was written to err */
} hub_args_result;

/*
 * hub_parse_args: --data-dir DIR (required), --simulated, and
 * --heartbeat-fd N (optional, once; decimal from HUB_HEARTBEAT_FD_MIN to
 * INT_MAX, no sign or leading zero; heartbeat_fd is -1 without it), or
 * --help.
 */
hub_args_result hub_parse_args(int argc, char **argv, hub_options *opt,
                               FILE *err);

/* hub_usage: the --help text. */
void hub_usage(FILE *out, const char *program);

/*
 * hub_run: run the hub until a stop signal or a fatal error, writing the
 * text log to log. Returns the exit status: 0 after a clean stop, 1 for
 * any failure, 2 for an unusable --heartbeat-fd (all logged). The
 * heartbeat descriptor is the caller's: hub_run never closes it.
 */
int hub_run(const hub_options *opt, FILE *log);

#endif
