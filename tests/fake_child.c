#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <time.h>
#include <unistd.h>

/*
 * test-fake-child: a stand-in for plant-capture and plant-hub in the
 * supervisor tests. It never touches I2C or storage.
 *
 *   test-fake-child EVENTS MODE [ARG...]
 *
 * EVENTS is a file it appends one line to at start ("start <pid>
 * <mono_ns>") and when it handles SIGTERM ("term <pid> <mono_ns>").
 * Modes:
 *   run               wait for SIGTERM, log it, exit 0
 *   ignore-term       ignore SIGTERM and wait (only SIGKILL ends it)
 *   exit N            exit with status N at once
 *   abort             abort() (a crash: SIGABRT)
 *   report            write what it inherited to stdout, then run
 *   counter FILE      count starts in FILE; start 4 runs SLEEP_MS
 *                     (argument 3) then exits 1, every other start
 *                     exits 1 at once
 */

static const char *g_events;

/* mono_ns: CLOCK_MONOTONIC, or 0 if the read fails. */
static uint64_t mono_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) +
           (uint64_t)ts.tv_nsec;
}

/* event: append one line to the events file with a single write. */
static void event(const char *what)
{
    char line[96];
    int len = snprintf(line, sizeof line, "%s %ld %" PRIu64 "\n", what,
                       (long)getpid(), mono_ns());
    int fd = open(g_events, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);

    if (fd < 0 || len <= 0 || write(fd, line, (size_t)len) != len) {
        _exit(90);
    }
    if (close(fd) != 0) {
        _exit(91);
    }
}

/* on_term: log SIGTERM and exit 0, as a clean program would. */
static void on_term(int sig)
{
    (void)sig;
    event("term");
    _exit(0);
}

/* wait_forever: block until a signal handler exits the process. */
static void wait_forever(void)
{
    for (;;) {
        pause();
    }
}

/* handle_term: install on_term for SIGTERM. */
static void handle_term(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    if (sigemptyset(&sa.sa_mask) != 0 || sigaction(SIGTERM, &sa, NULL) != 0) {
        _exit(92);
    }
}

/* report: open descriptors, blocked signals, SIGPIPE and stdin. */
static void report(void)
{
    sigset_t blocked;
    struct sigaction pipe_sa;
    char c;
    int fd;

    printf("fds");
    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) != -1) {
            printf(" %d", fd);
        }
    }
    printf("\n");
    if (sigprocmask(SIG_BLOCK, NULL, &blocked) != 0 ||
        sigaction(SIGPIPE, NULL, &pipe_sa) != 0) {
        _exit(93);
    }
    printf("blocked=%d\n", sigismember(&blocked, SIGTERM) == 1 ||
                           sigismember(&blocked, SIGINT) == 1 ||
                           sigismember(&blocked, SIGCHLD) == 1);
    printf("sigpipe=%s\n",
           pipe_sa.sa_handler == SIG_IGN ? "ignored" : "default");
    printf("stdin=%s\n", read(STDIN_FILENO, &c, 1) == 0 ? "eof" : "other");
    fprintf(stderr, "stderr line from %ld\n", (long)getpid());
    if (fflush(stdout) != 0) {
        _exit(94);
    }
}

/* counter: increment the number in path; returns the new value. */
static long counter(const char *path)
{
    FILE *f = fopen(path, "r");
    long n = 0;

    if (f != NULL) {
        if (fscanf(f, "%ld", &n) != 1) {
            n = 0;
        }
        (void)fclose(f);
    }
    n++;
    f = fopen(path, "w");
    if (f == NULL || fprintf(f, "%ld\n", n) < 0 || fclose(f) != 0) {
        _exit(95);
    }
    return n;
}

/* main: see the comment at the top. */
/* register_self: if FAKE_CHILD_REGISTRY names a file, append this
 * process's pid to it (one small O_APPEND write). The supervisor tests
 * use the list to tell a fake child that really ran (it reaches main)
 * from a process the ASan runtime clones at exit, which never does.
 * Returns 0, or -1 if the registry could not be written. */
static int register_self(void)
{
    const char *path = getenv("FAKE_CHILD_REGISTRY");
    char line[32];
    int fd;
    int n;
    int ok;

    if (path == NULL || path[0] == '\0') {
        return 0;
    }
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        return -1;
    }
    n = snprintf(line, sizeof line, "%ld\n", (long)getpid());
    ok = n > 0 && write(fd, line, (size_t)n) == (ssize_t)n;
    if (close(fd) != 0) {
        ok = 0;
    }
    return ok ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        return 2;
    }
    if (register_self() != 0) {
        return 89;
    }
    g_events = argv[1];
    event("start");
    if (strcmp(argv[2], "run") == 0) {
        handle_term();
        wait_forever();
    } else if (strcmp(argv[2], "ignore-term") == 0) {
        if (signal(SIGTERM, SIG_IGN) == SIG_ERR) {
            return 96;
        }
        wait_forever();
    } else if (strcmp(argv[2], "exit") == 0 && argc == 4) {
        return atoi(argv[3]);
    } else if (strcmp(argv[2], "abort") == 0) {
        struct rlimit no_core = {0, 0};

        /* A deliberate crash: leave no core file or crash report. When
         * core_pattern pipes to a handler (apport on Ubuntu), the kernel
         * runs it even with RLIMIT_CORE 0, and the process is not reaped
         * until it finishes (about 1 s here). Not dumpable skips that. */
        if (setrlimit(RLIMIT_CORE, &no_core) != 0) {
            return 98;
        }
#ifdef __linux__
        if (prctl(PR_SET_DUMPABLE, 0UL, 0UL, 0UL, 0UL) != 0) {
            return 88;
        }
#endif
        abort();
    } else if (strcmp(argv[2], "report") == 0) {
        handle_term();
        report();
        wait_forever();
    } else if (strcmp(argv[2], "counter") == 0 && argc == 5) {
        if (counter(argv[3]) == 4) {
            struct timespec ts;
            long ms = atol(argv[4]);

            ts.tv_sec = ms / 1000;
            ts.tv_nsec = (ms % 1000) * 1000000L;
            while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
            }
        }
        return 1;
    }
    return 97;
}
