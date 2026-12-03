#ifndef HUB_HUB_LINUX_H
#define HUB_HUB_LINUX_H

#include <stdio.h>

/*
 * The plant-hub process around the hub core (hub/hub.h): the data
 * folder, the Unix-domain socket, the event loop, signals and shutdown.
 * See "Hub behavior" and "Planned shutdown" in docs/design.md.
 *
 * Startup, in this order:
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
 * Fatal errors (storage, text log, clock, pselect): close every
 * connection (later readings unknown), still flush and close the log if
 * it is healthy, remove the socket, release the lock, exit status 1.
 */

#define HUB_SOCKET_NAME "hub.sock"
#define HUB_LOCK_NAME "hub.lock"

typedef struct {
    const char *data_dir;
    int simulated;
} hub_options;

/* What hub_parse_args found. */
typedef enum {
    HUB_ARGS_RUN = 0,
    HUB_ARGS_HELP,
    HUB_ARGS_ERROR    /* the reason was written to err */
} hub_args_result;

/*
 * hub_parse_args: --data-dir DIR (required) and --simulated, or --help.
 */
hub_args_result hub_parse_args(int argc, char **argv, hub_options *opt,
                               FILE *err);

/* hub_usage: the --help text. */
void hub_usage(FILE *out, const char *program);

/*
 * hub_run: run the hub until a stop signal or a fatal error, writing the
 * text log to log. Returns the exit status: 0 after a clean stop, 1 for
 * any failure (all logged).
 */
int hub_run(const hub_options *opt, FILE *log);

#endif
