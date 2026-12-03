#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Exit status tests for plant-soak-report (src/soak_report_main.c): 0 when
 * every given input was read, 1 when an input or stdout failed, 2 for a
 * usage error. The program is run as a child with fork and execv; its
 * inputs are small SIMULATED files the test writes. The path of the built
 * program is the first argument.
 */

#define PATH_CAP 512
#define ARG_MAX_COUNT 16
#define OUT_NONE 0       /* stdout to /dev/null */
#define OUT_READONLY 1   /* stdout open read-only: every write fails */

static const char *program;
static char temp_dir[PATH_CAP];
static char log_path[PATH_CAP];
static char missing_path[PATH_CAP];

/* run: the program's exit status with these arguments (NULL-terminated
 * after argv[0]); stderr is discarded. */
static int run(int out_mode, const char *const *args)
{
    const char *argv[ARG_MAX_COUNT];
    size_t n = 0;
    pid_t pid;
    int status;

    argv[n++] = program;
    while (*args != NULL) {
        assert(n < ARG_MAX_COUNT - 1);
        argv[n++] = *args++;
    }
    argv[n] = NULL;
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int out = open("/dev/null",
                       out_mode == OUT_READONLY ? O_RDONLY : O_WRONLY);
        int err = open("/dev/null", O_WRONLY);

        if (out < 0 || err < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            dup2(err, STDERR_FILENO) < 0) {
            _exit(126);
        }
        execv(program, (char *const *)argv);
        _exit(127);
    }
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

/* setup: a temporary folder with one small capture log. */
static void setup(void)
{
    const char *base = getenv("TMPDIR");
    const char *text = "SIMULATED sensor=light event=sample seq=1 "
                       "mono_ns=5\n";
    FILE *f;
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(temp_dir, sizeof temp_dir, "%s/soak-report-main.XXXXXX",
                 base);
    assert(n > 0 && n < (int)sizeof temp_dir);
    assert(mkdtemp(temp_dir) != NULL);
    n = snprintf(log_path, sizeof log_path, "%s/light.log", temp_dir);
    assert(n > 0 && n < (int)sizeof log_path);
    n = snprintf(missing_path, sizeof missing_path, "%s/none.log", temp_dir);
    assert(n > 0 && n < (int)sizeof missing_path);
    f = fopen(log_path, "w");
    assert(f != NULL);
    assert(fputs(text, f) >= 0);
    assert(fclose(f) == 0);
}

/* main: each exit status. */
int main(int argc, char **argv)
{
    assert(argc == 2);
    program = argv[1];
    setup();

    /* 0: --help, and a report from readable inputs */
    assert(run(OUT_NONE, (const char *const[]){ "--help", NULL }) == 0);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                NULL }) == 0);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--light-interval-s", "5",
                                                NULL }) == 0);
    /* 1: an input cannot be read (the report is still written) */
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--hub-log", missing_path,
                                                NULL }) == 1);
    assert(run(OUT_NONE, (const char *const[]){ "--store", missing_path,
                                                NULL }) == 1);
    /* 1: stdout cannot be written */
    assert(run(OUT_READONLY, (const char *const[]){ "--light-log", log_path,
                                                    NULL }) == 1);
    /* 2: usage errors */
    assert(run(OUT_NONE, (const char *const[]){ NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--bogus", "x", NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--light-log", log_path,
                                                NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--soil-interval-s", "0",
                                                NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--light-interval-s", "86401",
                                                NULL }) == 2);
    assert(run(OUT_NONE, (const char *const[]){ "--light-log", log_path,
                                                "--light-interval-s", "1x",
                                                NULL }) == 2);

    assert(unlink(log_path) == 0);
    assert(rmdir(temp_dir) == 0);
    puts("SIMULATED soak report program tests passed (exit status only; "
         "test-written files, no process, sensor or real soak)");
    return 0;
}
