#define _POSIX_C_SOURCE 200809L

#include "supervisor/supervisor.h"
#include "supervisor/supervisor_linux.h"

#include <stdio.h>

/*
 * plant-supervisor program: parse the arguments and run the supervisor
 * (supervisor/supervisor_linux.h) with its text log on stdout. Exit
 * status: 0 after a clean stop with every log line written, 1 for any
 * failure, 2 for a usage error.
 */

/* main: line-buffer stdout, parse, run. */
int main(int argc, char **argv)
{
    const char *program =
        argc > 0 && argv[0] != NULL ? argv[0] : "plant-supervisor";
    static supervisor_options opt;
    supervisor_timing timing;

    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "%s: warning: cannot line-buffer stdout; output "
                        "may be lost if the run is killed\n", program);
    }
    switch (supervisor_parse_args(argc, argv, &opt, stderr)) {
    case SUPERVISOR_ARGS_HELP:
        supervisor_usage(stdout, program);
        return fflush(stdout) != 0 || ferror(stdout) ? 1 : 0;
    case SUPERVISOR_ARGS_ERROR:
        fprintf(stderr, "Try '%s --help'.\n", program);
        return 2;
    case SUPERVISOR_ARGS_RUN:
        break;
    }
    supervisor_default_timing(&timing);
    return supervisor_run(&opt, &timing, stdout);
}
