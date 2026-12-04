#define _POSIX_C_SOURCE 200809L

#include "capture_hb_pipe.h"
#include "capture_socket.h"
#include "capture_store.h"
#include "sensors/capture.h"
#include "sensors/capture_args.h"
#include "sensors/capture_linux.h"
#include "sensors/capture_log.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

/*
 * plant-capture program: one process per sensor. It runs capture_run
 * with the real Linux seams and one sink, chosen by the arguments:
 * - --hub-socket PATH: a capture_socket sink, so every result is sent to
 *   the hub (wire v1) and written to the text log on stdout;
 * - --store-dir DIR: a capture_store sink, so every result goes to the
 *   text log and to this sensor's own storage log (TEMPORARY per-sensor
 *   storage; see capture_store.h).
 * With --heartbeat-fd N (added by plant-supervisor for a ":hb" child),
 * that sink is wrapped by capture_hb_pipe, which also sends one contract
 * v1 heartbeat per tick on fd N (capture_hb_pipe.h).
 * Only this file reaches /dev/i2c-N. The test suite runs it only as
 * test-capture-sim, built with a fake device and without i2c_linux.c
 * (tests/capture_sim_env.c).
 */

/*
 * ignore_sigpipe: a closed stdout reader then makes the log write fail
 * with EPIPE (a logged sink failure, after which storage is still flushed
 * and closed) instead of killing the process with buffered records.
 * Returns 0 or the errno of the failed sigaction.
 */
static int ignore_sigpipe(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    if (sigemptyset(&sa.sa_mask) != 0 ||
        sigaction(SIGPIPE, &sa, NULL) != 0) {
        return errno != 0 ? errno : EINVAL;
    }
    return 0;
}

/*
 * close_socket_sink: close the hub socket sink, reporting a failure on
 * stderr. Returns 0 or 1 (a failure).
 */
static int close_socket_sink(capture_socket *sock, const char *program)
{
    int err = capture_socket_close(sock);

    if (err == 0) {
        return 0;
    }
    fprintf(stderr, "%s: closing the hub socket sink failed: %s\n",
            program, strerror(err));
    return 1;
}

/*
 * close_store_sink: flush and close per-sensor storage, reporting a
 * failure on stderr. Returns 0 or 1 (a failure).
 */
static int close_store_sink(capture_store *store, const char *program)
{
    int err = capture_store_close(store);

    if (err == 0) {
        return 0;
    }
    if (store->closed_ok) {
        fprintf(stderr, "%s: storage was flushed and closed, but writing "
                        "its store_close line failed: %s\n", program,
                strerror(err));
    } else {
        fprintf(stderr, "%s: closing storage failed: %s\n", program,
                strerror(err));
    }
    return 1;
}

/* main: parse the arguments, open the sink, capture until stopped. */
int main(int argc, char **argv)
{
    const char *program =
        argc > 0 && argv[0] != NULL ? argv[0] : "plant-capture";
    capture_config cfg;
    capture_env env;
    capture_sink sink;
    capture_outcome outcome;
    capture_output output;
    capture_exit result;
    int64_t exit_mono_ns = 0;
    int exit_clock_err;
    static capture_store store;   /* holds the writer's batch buffer */
    static capture_socket sock;
    static capture_hb_pipe hb;
    int err;
    int rc;

    /* Line-buffer stdout, as sensor-diag does, before any output. */
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "%s: warning: cannot line-buffer stdout; output "
                        "may be lost if the run is killed\n", program);
    }

    switch (capture_parse_args_output(argc, argv, &cfg, &output, stderr)) {
    case CAPTURE_ARGS_HELP:
        capture_usage(stdout, program);
        return fflush(stdout) != 0 || ferror(stdout) ? 1 : 0;
    case CAPTURE_ARGS_ERROR:
        fprintf(stderr, "Try '%s --help'.\n", program);
        return 2;
    case CAPTURE_ARGS_RUN:
        break;
    }

    err = ignore_sigpipe();
    if (err != 0) {
        fprintf(stderr, "%s: ignoring SIGPIPE failed: %s\n", program,
                strerror(err));
        return 1;
    }
    err = capture_linux_install_stop_handlers();
    if (err != 0) {
        fprintf(stderr, "%s: installing the stop handlers failed: %s\n",
                program, strerror(err));
        return 1;
    }
    capture_linux_env(&env);

    /* Checked before any sink opens, so a bad descriptor leaves nothing
     * to close. An invalid descriptor is a configuration error (exit 2,
     * not restarted by plant-supervisor); a failed fcntl on a valid one
     * is a runtime error (exit 1). */
    if (output.heartbeat_fd >= 0) {
        err = capture_hb_pipe_prepare_fd(output.heartbeat_fd);
        if (err != 0) {
            fprintf(stderr, "%s: --heartbeat-fd %d is not usable: %s\n",
                    program, output.heartbeat_fd,
                    err == EINVAL ? "not open for writing" : strerror(err));
            return capture_hb_pipe_prepare_exit_status(err);
        }
    }

    if (output.hub_socket != NULL) {
        err = capture_socket_open(&sock, stdout, output.hub_socket, &cfg,
                                  &env, CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES);
        if (err != 0) {
            fprintf(stderr, "%s: opening the hub socket sink for '%s' "
                            "failed: %s\n", program, output.hub_socket,
                    strerror(err));
            return 1;
        }
        sink.emit_sample = capture_socket_emit_sample;
        sink.emit_heartbeat = capture_socket_emit_heartbeat;
        sink.ctx = &sock;
    } else {
        err = capture_store_open(&store, stdout, output.store_dir, &cfg,
                                 &env);
        if (err != 0) {
            fprintf(stderr, "%s: opening storage in '%s' failed: %s\n",
                    program, output.store_dir, strerror(err));
            return 1;
        }
        sink.emit_sample = capture_store_emit_sample;
        sink.emit_heartbeat = capture_store_emit_heartbeat;
        sink.ctx = &store;
    }
    if (output.heartbeat_fd >= 0) {
        err = capture_hb_pipe_init(&hb, &sink, output.heartbeat_fd,
                                   cfg.sensor, &env, stdout);
        if (err != 0) {
            fprintf(stderr, "%s: setting up heartbeats on fd %d failed: "
                            "%s\n", program, output.heartbeat_fd,
                    strerror(err));
            (void)(output.hub_socket != NULL
                       ? close_socket_sink(&sock, program)
                       : close_store_sink(&store, program));
            return 1;
        }
        sink = capture_hb_pipe_sink(&hb);
    }

    result = capture_run(&cfg, &env, &sink, &outcome);
    rc = capture_exit_status(result);

    /* The exit line's time; a failed read is logged, never invented. */
    exit_clock_err = capture_read_clock_ns(&env, CAPTURE_CLOCK_MONOTONIC,
                                           &exit_mono_ns);
    if (capture_log_exit(stdout, cfg.sensor, env.is_simulated, &outcome,
                         exit_mono_ns, exit_clock_err) != 0) {
        /* stdout is broken, so the exit reason goes to stderr too. */
        fprintf(stderr, "%s: writing the exit line failed; exit=%s "
                        "errno=%d mono_errno=%d\n", program,
                capture_exit_name(result), outcome.exit_errno,
                exit_clock_err);
        rc = 1;
    }
    if (output.hub_socket != NULL ? close_socket_sink(&sock, program) != 0
                                  : close_store_sink(&store, program) != 0) {
        rc = 1;
    }
    return rc;
}
