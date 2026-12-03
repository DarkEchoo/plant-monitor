#define _POSIX_C_SOURCE 200809L

#include "recorder_sys.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

/*
 * The real syscall table of the soak recorder, and its stop wait. Linux
 * only (sigtimedwait). The stop signals are blocked and taken with
 * sigtimedwait, so a SIGTERM that arrives at any moment, even just before
 * the wait starts, ends the wait at once and nothing runs in a handler.
 */

#define NS_PER_S UINT64_C(1000000000)

/* real_open: read-only, close-on-exec. */
static int real_open(const char *path)
{
    return open(path, O_RDONLY | O_CLOEXEC);
}

/* real_opendir: opendir (glibc opens it with O_CLOEXEC). */
static DIR *real_opendir(const char *path)
{
    return opendir(path);
}

/* real_getpid: getpid as a long. */
static long real_getpid(void)
{
    return (long)getpid();
}

/* stop_set: SIGTERM and SIGINT. */
static int stop_set(sigset_t *set)
{
    if (sigemptyset(set) != 0 || sigaddset(set, SIGTERM) != 0 ||
        sigaddset(set, SIGINT) != 0) {
        return errno != 0 ? errno : EINVAL;
    }
    return 0;
}

/* soak_block_stop_signals: see recorder_sys.h. */
int soak_block_stop_signals(void)
{
    sigset_t set;
    int err = stop_set(&set);

    if (err != 0) {
        return err;
    }
    return sigprocmask(SIG_BLOCK, &set, NULL) != 0 ? errno : 0;
}

/*
 * real_wait_until: sigtimedwait for a stop signal until the deadline.
 * EINTR (another signal) and EAGAIN (the timeout) both go round again and
 * check the clock, so the deadline is kept however the wait ends. A past
 * deadline still polls once (zero timeout), so a pending stop is taken
 * now rather than after one more sample.
 */
static int real_wait_until(uint64_t deadline_ns, int *stop)
{
    sigset_t set;
    int err = stop_set(&set);

    *stop = 0;
    if (err != 0) {
        return err;
    }
    for (;;) {
        struct timespec now;
        struct timespec left;
        uint64_t now_ns;
        uint64_t left_ns;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return errno;
        }
        now_ns = (uint64_t)now.tv_sec * NS_PER_S + (uint64_t)now.tv_nsec;
        left_ns = now_ns < deadline_ns ? deadline_ns - now_ns : 0;
        left.tv_sec = (time_t)(left_ns / NS_PER_S);
        left.tv_nsec = (long)(left_ns % NS_PER_S);
        if (sigtimedwait(&set, NULL, &left) >= 0) {
            *stop = 1;
            return 0;
        }
        if (errno != EAGAIN && errno != EINTR) {
            return errno;
        }
        if (left_ns == 0 && errno == EAGAIN) {
            return 0;                    /* deadline passed, no stop */
        }
    }
}

const soak_sys soak_real_sys = {
    real_open, fstat, pread, close, real_opendir, readdir, closedir,
    clock_gettime, real_wait_until, real_getpid
};
