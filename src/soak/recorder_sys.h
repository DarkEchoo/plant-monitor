#ifndef SOAK_RECORDER_SYS_H
#define SOAK_RECORDER_SYS_H

/*
 * Internal syscall seam for the soak recorder. Only recorder.c, the real
 * table (recorder_linux.c), the program and the tests use it. Including
 * files must define _POSIX_C_SOURCE 200809L first.
 *
 * A replacement function that fails must set errno as the real call does:
 * the recorder logs that errno.
 */

#include "soak/recorder.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

struct soak_sys {
    int (*open)(const char *path);       /* open(path, O_RDONLY|O_CLOEXEC) */
    int (*fstat)(int fd, struct stat *st);
    ssize_t (*pread)(int fd, void *buf, size_t len, off_t offset);
    int (*close)(int fd);
    DIR *(*opendir)(const char *path);
    struct dirent *(*readdir)(DIR *dir);  /* NULL + errno 0 at the end */
    int (*closedir)(DIR *dir);
    int (*clock_gettime)(clockid_t clock, struct timespec *ts);
    /*
     * wait_until: block until CLOCK_MONOTONIC reaches deadline_ns or a
     * stop is requested. Returns 0 with *stop set to 1 (stop requested)
     * or 0 (deadline reached), or an errno.
     */
    int (*wait_until)(uint64_t deadline_ns, int *stop);
    long (*getpid)(void);
};

/* The real table (recorder_linux.c; Linux only). */
extern const soak_sys soak_real_sys;

/*
 * soak_block_stop_signals: block SIGTERM and SIGINT in this thread so
 * the real wait_until receives them with sigtimedwait, with no handler
 * and no race between checking a flag and sleeping. Returns 0 or errno.
 */
int soak_block_stop_signals(void);

#endif
