#ifndef CAPTURE_SOCKET_SYS_H
#define CAPTURE_SOCKET_SYS_H

/*
 * Internal syscall seam for capture_socket. Only capture_socket.c and its
 * tests use it; product code calls capture_socket_open. Including files
 * must define _POSIX_C_SOURCE 200809L first (for ssize_t).
 *
 * A replacement function that fails must set errno exactly as the real
 * call does: the sink reads errno right after the call.
 */

#include "capture_socket.h"

#include <sys/socket.h>
#include <sys/types.h>

typedef struct capture_socket_sys {
    int (*socket)(int domain, int type, int protocol);
    /* Make fd non-blocking and close-on-exec: 0, or -1 with errno set. */
    int (*set_flags)(int fd);
    int (*setsockopt)(int fd, int level, int name, const void *value,
                      socklen_t len);
    int (*getsockopt)(int fd, int level, int name, void *value,
                      socklen_t *len);
    int (*connect)(int fd, const struct sockaddr *addr, socklen_t len);
    ssize_t (*send)(int fd, const void *buf, size_t len, int flags);
    int (*close)(int fd);
} capture_socket_sys;

extern const capture_socket_sys capture_socket_real_sys;

/* capture_socket_open with an explicit syscall table that outlives cs. */
int capture_socket_open_sys(capture_socket *cs, FILE *log, const char *path,
                            const capture_config *cfg,
                            const capture_env *env, int sndbuf_request_bytes,
                            const capture_socket_sys *sys);

#endif
