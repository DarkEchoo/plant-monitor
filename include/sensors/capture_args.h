#ifndef SENSORS_CAPTURE_ARGS_H
#define SENSORS_CAPTURE_ARGS_H

#include "sensors/capture.h"

#include <stdio.h>

/*
 * Command-line options for plant-capture (src/capture_main.c): one
 * program, run as two processes (one per sensor). The output options are
 * --hub-socket (wire v1 to the hub, as the systemd unit runs it) and
 * --store-dir (the older per-sensor storage mode); see below.
 *
 *   --sensor light|soil  required
 *   --bus N              required; no default, because init writes to the
 *                        bus (BH1750 Power On, soil software reset)
 *   --addr ADDR          light 0x23 (default) or 0x5c; soil 0x36 (default)
 *                        to 0x39
 *   --tick-ms N          PROPOSED 10000; 100 to 3600000
 *   --every N            ticks between attempts; PROPOSED light 1, soil 6;
 *                        1 to 1000
 *   --store-dir DIR      capture_parse_args_store only (required there):
 *                        the TEMPORARY per-sensor storage directory, from
 *                        before the hub; capture_parse_args rejects it
 *   --hub-socket PATH    capture_parse_args_output only: the hub's
 *                        Unix-domain socket (capture_socket.h);
 *                        capture_parse_args and _store reject it
 *   --heartbeat-fd N     capture_parse_args_output only, optional: send
 *                        supervisor heartbeats (contract v1, agreed;
 *                        capture_hb_pipe.h) on descriptor N, 3 or more;
 *                        --tick-ms is then at most 20000;
 *                        capture_parse_args and _store reject it
 *   --help
 *
 * Numbers are decimal; addresses may also be hex (0x23). Options may not
 * repeat, and a value may not start with "--". Arguments are checked in
 * order, so --help wins only when no earlier argument is an error (as in
 * sensor-diag). Every other capture_config field keeps its proposed value
 * (capture_config_proposed).
 */

#define CAPTURE_ARGS_TICK_MS_MIN 100u
#define CAPTURE_ARGS_TICK_MS_MAX 3600000u
#define CAPTURE_ARGS_EVERY_MAX   1000u
/* With --heartbeat-fd: one heartbeat per tick must beat the supervisor's
 * 30 s deadline (SUPERVISOR_HB_TIMEOUT_NS) with room to spare. */
#define CAPTURE_ARGS_HB_TICK_MS_MAX 20000u

typedef enum {
    CAPTURE_ARGS_RUN,    /* *cfg is filled in */
    CAPTURE_ARGS_HELP,   /* --help was given */
    CAPTURE_ARGS_ERROR   /* an error was printed to err */
} capture_args_result;

/* Parse argv. On RUN *cfg is written; otherwise it is untouched. */
capture_args_result capture_parse_args(int argc, char *const argv[],
                                       capture_config *cfg, FILE *err);

/*
 * capture_parse_args_store: capture_parse_args plus a required
 * --store-dir DIR, for plant-capture's TEMPORARY per-sensor storage (see
 * capture_store.h). On RUN *store_dir points into argv; otherwise *cfg and
 * *store_dir are untouched. capture_parse_args itself still rejects
 * --store-dir as an unknown argument. As in capture_parse_args, NULL
 * pointers (here also store_dir) return ERROR without printing.
 */
capture_args_result capture_parse_args_store(int argc, char *const argv[],
                                             capture_config *cfg,
                                             const char **store_dir,
                                             FILE *err);

/* Where plant-capture sends its results: exactly one is non-NULL. */
typedef struct {
    const char *store_dir;    /* --store-dir: TEMPORARY per-sensor storage */
    const char *hub_socket;   /* --hub-socket: the hub (capture_socket.h) */
    int heartbeat_fd;         /* --heartbeat-fd, or -1 if not given */
} capture_output;

/*
 * capture_parse_args_output: capture_parse_args plus exactly one output,
 * --hub-socket PATH or --store-dir DIR (both non-empty), and an optional
 * --heartbeat-fd N (3 to INT_MAX; heartbeat_fd -1 when absent). On RUN *out
 * points into argv; otherwise *cfg and *out are untouched. A NULL out
 * returns ERROR without printing.
 */
capture_args_result capture_parse_args_output(int argc, char *const argv[],
                                              capture_config *cfg,
                                              capture_output *out,
                                              FILE *err);

/* Usage text, marking the rates as proposals. */
void capture_usage(FILE *out, const char *program);

/*
 * Process exit status for a run's result: 0 for STOPPED, 2 for USAGE and
 * 1 for every failure. PROVISIONAL until the supervisor's needs are
 * agreed; the program also logs capture_exit_name.
 */
int capture_exit_status(capture_exit result);

#endif
