#define _POSIX_C_SOURCE 200809L

#include "ipc/heartbeat.h"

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
 *   countexit FILE N CODE  count starts in FILE; starts 1 to N exit 1,
 *                     later ones exit CODE
 *   beat ROLE STEPS   heartbeats (contract v1) on the fd after
 *                     "--heartbeat-fd" (the supervisor appends it for a
 *                     ":hb" child). ROLE is light, soil or hub. STEPS
 *                     run in order, comma-separated; then the child stays
 *                     alive and silent until SIGTERM:
 *                       ok / deg   one valid OK / DEGRADED message
 *                       wrong      a message from another process
 *                       magic      a message with a bad magic
 *                       half       the first 8 bytes of a valid message
 *                       rest       the last 8 bytes of a valid message
 *                       part7      7 bytes of a valid message
 *                       close      close the heartbeat fd
 *                       nosig      ignore SIGTERM from here on
 *                       exit1      exit with status 1
 *                       sN         sleep N ms
 *                       loop       start the steps again
 *                     A write failure other than EAGAIN exits 87.
 * In "report" mode it also prints the flags of fd 3 if it is open and
 * the last two arguments.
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
static void report(int argc, char **argv)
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
    {
        int fl = fcntl(3, F_GETFL);
        int fdfl = fcntl(3, F_GETFD);

        if (fl != -1) {
            printf("fd3 wronly=%d nonblock=%d cloexec=%d\n",
                   (fl & O_ACCMODE) == O_WRONLY, (fl & O_NONBLOCK) != 0,
                   fdfl != -1 && (fdfl & FD_CLOEXEC) != 0);
        }
    }
    fprintf(stderr, "stderr line from %ld\n", (long)getpid());
    printf("last_args=%s %s\n", argv[argc - 2], argv[argc - 1]);
    if (fflush(stdout) != 0) {
        _exit(94);
    }
}

/* sleep_for: sleep ms milliseconds, resuming after signals. */
static void sleep_for(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* hb_fd_arg: the number after a trailing "--heartbeat-fd", or -1. */
static int hb_fd_arg(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[argc - 2], "--heartbeat-fd") == 0) {
        return atoi(argv[argc - 1]);
    }
    return -1;
}

/* send_bytes: write n bytes of one message; EAGAIN skips it, any other
 * failure (or a short write) exits 87. */
static void send_bytes(int fd, const uint8_t *b, size_t n)
{
    ssize_t w;

    do {
        w = write(fd, b, n);
    } while (w < 0 && errno == EINTR);
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return;
    }
    if (w != (ssize_t)n) {
        _exit(87);
    }
}

/* beat: run the heartbeat STEPS (see the comment at the top). */
static void beat(int fd, unsigned role, const char *steps)
{
    const char *at = steps;
    uint8_t m[HEARTBEAT_MESSAGE_BYTES];

    while (*at != '\0') {
        const char *end = strchr(at, ',');
        size_t len = end != NULL ? (size_t)(end - at) : strlen(at);
        char step[16];

        if (len == 0 || len >= sizeof step) {
            _exit(86);
        }
        memcpy(step, at, len);
        step[len] = '\0';
        at = end != NULL ? end + 1 : at + len;
        if (strcmp(step, "loop") == 0) {
            at = steps;
            continue;
        }
        if (step[0] == 's' && step[1] >= '0' && step[1] <= '9') {
            sleep_for(atol(step + 1));
            continue;
        }
        if (strcmp(step, "nosig") == 0) {
            if (signal(SIGTERM, SIG_IGN) == SIG_ERR) {
                _exit(96);
            }
            continue;
        }
        if (strcmp(step, "close") == 0) {
            if (close(fd) != 0) {
                _exit(85);
            }
            continue;
        }
        if (strcmp(step, "exit1") == 0) {
            _exit(1);
        }
        if (heartbeat_encode(strcmp(step, "wrong") == 0 ? role % 3 + 1 : role,
                             strcmp(step, "deg") == 0 ? 1 : 0, mono_ns(),
                             m) != 0) {
            _exit(84);
        }
        if (strcmp(step, "magic") == 0) {
            m[0] = 'X';
        }
        if (strcmp(step, "half") == 0) {
            send_bytes(fd, m, 8);
        } else if (strcmp(step, "rest") == 0) {
            send_bytes(fd, m + 8, 8);
        } else if (strcmp(step, "part7") == 0) {
            send_bytes(fd, m, 7);
        } else if (strcmp(step, "ok") == 0 || strcmp(step, "deg") == 0 ||
                   strcmp(step, "wrong") == 0 ||
                   strcmp(step, "magic") == 0) {
            send_bytes(fd, m, sizeof m);
        } else {
            _exit(83);    /* an unknown step is a test bug */
        }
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

/* main: run the MODE in argv[2] (see the top of this file). */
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
        report(argc, argv);
        wait_forever();
    } else if (strcmp(argv[2], "beat") == 0 && argc >= 5) {
        int fd = hb_fd_arg(argc, argv);
        unsigned role = heartbeat_process_from_name(argv[3],
                                                    strlen(argv[3]));

        if (fd < 0 || role == 0) {
            return 2;
        }
        handle_term();
        beat(fd, role, argv[4]);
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
    } else if (strcmp(argv[2], "countexit") == 0 && argc == 6) {
        return counter(argv[3]) <= atol(argv[4]) ? 1 : atoi(argv[5]);
    }
    return 97;
}
