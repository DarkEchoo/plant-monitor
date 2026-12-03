#ifndef SOAK_RECORDER_ARGS_H
#define SOAK_RECORDER_ARGS_H

#include "soak/recorder.h"

#include <stdio.h>

/*
 * Arguments of plant-soak-recorder:
 *   --out-dir DIR        required; a new folder (created, must not exist),
 *                        never under /tmp or /dev/shm (RAM, lost at reboot)
 *   --interval-s N       seconds between samples, 1 to 3600 (default 60)
 *   --samples N          stop after N samples, 1 to 10000000 (default: run
 *                        until SIGTERM or SIGINT)
 *   --hub-log PATH       the hub's text log to count events from
 *   --light-log PATH     the light capture's text log
 *   --soil-log PATH      the soil capture's text log
 *   --expect-supervisor  report a missing supervisor (off until it exists)
 *   --simulated          label every line SIMULATED
 *   --proc-root DIR      where /proc is (default /proc; for tests)
 *   --help
 *
 * Paths may not contain spaces or control characters, so every log line
 * stays plain key=value text.
 */

typedef enum soak_args_result {
    SOAK_ARGS_RUN,
    SOAK_ARGS_HELP,
    SOAK_ARGS_ERROR      /* the reason was written to err */
} soak_args_result;

typedef struct soak_options {
    soak_config cfg;     /* ticks_per_s is left 0 for the caller */
    const char *out_dir;
} soak_options;

/* soak_parse_args: fill *opt from argv (strings are not copied). */
soak_args_result soak_parse_args(int argc, char **argv, soak_options *opt,
                                 FILE *err);

/* soak_path_is_ram: path is /tmp or /dev/shm or inside one (RAM, lost
 * at reboot). The program also checks the folder's real path. */
int soak_path_is_ram(const char *path);

/* soak_usage: the --help text. */
void soak_usage(FILE *out, const char *program);

#endif
