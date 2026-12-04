#include "hub/hub_linux.h"

#include <stdio.h>

/*
 * plant-hub program: parse the arguments and run the hub (hub/hub_linux.h)
 * with its text log on stdout. Exit status: 0 after a clean stop, 1 for
 * any failure, 2 for a usage error or an unusable --heartbeat-fd (a
 * configuration error plant-supervisor does not restart).
 */

/* main: line-buffer stdout, parse, run. */
int main(int argc, char **argv)
{
    const char *program =
        argc > 0 && argv[0] != NULL ? argv[0] : "plant-hub";
    hub_options opt;
    int rc;

    /* Line-buffer stdout, as plant-capture does, before any output. */
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "%s: warning: cannot line-buffer stdout; output "
                        "may be lost if the run is killed\n", program);
    }
    switch (hub_parse_args(argc, argv, &opt, stderr)) {
    case HUB_ARGS_HELP:
        hub_usage(stdout, program);
        return fflush(stdout) != 0 || ferror(stdout) ? 1 : 0;
    case HUB_ARGS_ERROR:
        fprintf(stderr, "Try '%s --help'.\n", program);
        return 2;
    case HUB_ARGS_RUN:
        break;
    }
    rc = hub_run(&opt, stdout);
    if (rc == 2) {
        fprintf(stderr, "%s: --heartbeat-fd %d is not usable; see the text "
                        "log\n", program, opt.heartbeat_fd);
    } else if (rc != 0) {
        fprintf(stderr, "%s: stopped after a failure; see the text log\n",
                program);
    }
    return rc;
}
