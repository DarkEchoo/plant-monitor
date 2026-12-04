#ifndef SUPERVISOR_LINUX_SYS_H
#define SUPERVISOR_LINUX_SYS_H

/*
 * Internal seam for supervisor_linux.c: the child-side steps between fork
 * and execv, so tests can hold a child exactly inside the parent-death
 * race window. Only supervisor_linux.c and its tests use it. Including
 * files must define _POSIX_C_SOURCE 200809L first.
 */

#include "supervisor/supervisor_linux.h"

#include <signal.h>
#include <sys/select.h>
#include <sys/types.h>

typedef struct supervisor_sys {
    /* Set the parent-death signal: 0, or -1 with errno set (ENOSYS where
     * the system has none). */
    int (*set_parent_death_signal)(int signal_number);
    pid_t (*getppid)(void);
    /* Test hook, run in the child just before set_parent_death_signal;
     * NULL in production. Only async-signal-safe calls are allowed. */
    void (*before_parent_death)(void *ctx);
    void *hook_ctx;
    /* The main loop's wait: pselect in production; tests make it fail to
     * reach the fatal path. Must not be NULL. */
    int (*pselect)(int nfds, fd_set *r, fd_set *w, fd_set *e,
                   const struct timespec *timeout, const sigset_t *mask);
    /* Heartbeat pipe reads: read(2) in production; a test makes it never
     * run dry, to show the loop still stops and checks deadlines. Must
     * not be NULL. */
    ssize_t (*read)(int fd, void *buf, size_t len);
} supervisor_sys;

extern const supervisor_sys supervisor_real_sys;

/*
 * supervisor_child_guard: the parent-death steps run in a new child:
 * the hook, set_parent_death_signal(SIGTERM), then compare getppid()
 * with expected_parent. Returns 0 (go on to execv), 1 (the parent is
 * already gone: exit SUPERVISOR_ORPHAN_EXIT_STATUS) or -1 with errno
 * set (setting the signal failed; ENOSYS is not a failure and returns 0
 * after the getppid check).
 */
int supervisor_child_guard(pid_t expected_parent, const supervisor_sys *sys);

/* supervisor_run with an explicit seam that outlives the call. */
int supervisor_run_sys(const supervisor_options *opt,
                       const supervisor_timing *timing, FILE *log,
                       const supervisor_sys *sys);

#endif
