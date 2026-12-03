/* realpath is XSI: glibc declares it only with _XOPEN_SOURCE. */
#define _XOPEN_SOURCE 700

#include "soak/recorder.h"
#include "soak/recorder_args.h"
#include "soak/recorder_sys.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * plant-soak-recorder: create the output folder, open recorder.log in it,
 * and run the recorder (soak/recorder.h) until SIGTERM, SIGINT or
 * --samples. Exit status: 0 after a clean stop, 1 for any failure, 2 for
 * a usage error. Errors before the log exists go to stderr.
 */

#define PATH_CAP 512

/* open_log: mkdir out_dir (it must be new) and create recorder.log. */
static FILE *open_log(const char *program, const char *out_dir)
{
    char path[PATH_CAP];
    FILE *f;
    int fd;
    int n = snprintf(path, sizeof path, "%s/recorder.log", out_dir);

    if (n < 0 || n >= (int)sizeof path) {
        fprintf(stderr, "%s: --out-dir path is too long\n", program);
        return NULL;
    }
    if (mkdir(out_dir, 0755) != 0) {
        fprintf(stderr, "%s: creating '%s' failed: %s%s\n", program, out_dir,
                strerror(errno),
                errno == EEXIST ? " (it must be a new folder)" : "");
        return NULL;
    }
    /* A relative path or a link can still lead into RAM: check the real
     * path of the new folder, and remove it if refused. */
    {
        char *real = realpath(out_dir, NULL);
        int ram;

        if (real == NULL) {
            fprintf(stderr, "%s: realpath of '%s' failed: %s\n", program,
                    out_dir, strerror(errno));
            return NULL;
        }
        ram = soak_path_is_ram(real);
        if (ram) {
            fprintf(stderr, "%s: '%s' is under /tmp or /dev/shm (RAM, lost "
                    "at reboot); use a folder under your home\n", program,
                    real);
            if (rmdir(out_dir) != 0) {
                fprintf(stderr, "%s: removing '%s' failed: %s\n", program,
                        out_dir, strerror(errno));
            }
        }
        free(real);
        if (ram) {
            return NULL;
        }
    }
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "%s: creating '%s' failed: %s\n", program, path,
                strerror(errno));
        return NULL;
    }
    f = fdopen(fd, "w");
    if (f == NULL) {
        fprintf(stderr, "%s: fdopen of '%s' failed: %s\n", program, path,
                strerror(errno));
        if (close(fd) != 0) {
            fprintf(stderr, "%s: close failed: %s\n", program,
                    strerror(errno));
        }
        return NULL;
    }
    return f;
}

/* main: parse, block the stop signals, open the log, run, close. */
int main(int argc, char **argv)
{
    const char *program =
        argc > 0 && argv[0] != NULL ? argv[0] : "plant-soak-recorder";
    soak_options opt;
    soak_recorder *r = NULL;
    FILE *log = NULL;
    long ticks;
    int err;
    int status = 1;

    switch (soak_parse_args(argc, argv, &opt, stderr)) {
    case SOAK_ARGS_HELP:
        soak_usage(stdout, program);
        return fflush(stdout) != 0 || ferror(stdout) ? 1 : 0;
    case SOAK_ARGS_ERROR:
        fprintf(stderr, "Try '%s --help'.\n", program);
        return 2;
    case SOAK_ARGS_RUN:
        break;
    }
    errno = 0;
    ticks = sysconf(_SC_CLK_TCK);
    if (ticks <= 0) {
        fprintf(stderr, "%s: sysconf(_SC_CLK_TCK) failed: %s\n", program,
                errno != 0 ? strerror(errno) : "no value");
        return 1;
    }
    opt.cfg.ticks_per_s = ticks;
    /* Before any other work, so no stop signal can be lost. */
    err = soak_block_stop_signals();
    if (err != 0) {
        fprintf(stderr, "%s: blocking SIGTERM/SIGINT failed: %s\n", program,
                strerror(err));
        return 1;
    }
    /* SIGHUP is ignored so an SSH disconnect cannot end the soak: the
     * recorder writes only to its file, never to the terminal. */
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR ||
        signal(SIGHUP, SIG_IGN) == SIG_ERR) {
        fprintf(stderr, "%s: ignoring SIGPIPE/SIGHUP failed: %s\n", program,
                strerror(errno));
        return 1;
    }
    /* soak_recorder holds about 20 KiB of tails: keep it off the stack. */
    r = calloc(1, sizeof *r);
    if (r == NULL) {
        fprintf(stderr, "%s: out of memory\n", program);
        return 1;
    }
    log = open_log(program, opt.out_dir);
    if (log == NULL) {
        goto cleanup;
    }
    err = soak_run(r, &opt.cfg, log, &soak_real_sys);
    if (err != 0) {
        fprintf(stderr, "%s: stopped after a failure: %s; see the log\n",
                program, strerror(err));
    } else {
        status = 0;
    }
cleanup:
    if (log != NULL && fclose(log) != 0) {
        fprintf(stderr, "%s: closing recorder.log failed: %s\n", program,
                strerror(errno));
        status = 1;
    }
    free(r);
    return status;
}
