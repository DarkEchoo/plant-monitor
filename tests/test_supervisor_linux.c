#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "supervisor/supervisor.h"
#include "supervisor/supervisor_linux.h"
#include "../src/supervisor/supervisor_linux_sys.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

/*
 * Process tests for plant-supervisor, with real fork/exec/waitpid and
 * test-fake-child (tests/fake_child.c) standing in for the sensor and
 * hub programs. No I2C device, sensor, hub or storage log is used, and
 * nothing here is a live or soak result.
 *
 * Each supervisor runs in a forked process P with short timings. The test
 * process makes itself a child subreaper (Linux), so children orphaned
 * by a killed P come back to it and can be checked and reaped.
 *
 * Most tests are about a child that EXITS or is KILLED. The heartbeat
 * tests (test_hb_*) use a ":hb" fake child that sends scripted messages
 * of contract v1 (ipc/heartbeat.h) and stands in for a stuck program.
 * test_hb_capture_sim runs the real plant-capture main with a fake,
 * failing I2C device (test-capture-sim). The hub sends no heartbeats
 * yet and is not tested here.
 */

#define MS UINT64_C(1000000)
#define WAIT_MS 8000
#define PATH_CAP 512

static char g_fake[PATH_CAP];
static char g_capture_sim[PATH_CAP];   /* test-capture-sim, next to it */

typedef struct {
    char dir[PATH_CAP];
    char run_dir[PATH_CAP];
    char log[PATH_CAP];
    char err[PATH_CAP];
} ctx;

/* sleep_ms: sleep without signals interrupting the total. */
static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* fast_timing: short timings so a test takes about a second. */
static void fast_timing(supervisor_timing *t)
{
    t->backoff_base_ns = 50 * MS;
    t->backoff_cap_ns = 200 * MS;
    t->reset_after_ns = 1000 * MS;
    t->heartbeat_ns = 200 * MS;
    t->stop_first_ns = 300 * MS;
    t->stop_last_ns = 300 * MS;
    t->hb_first_ns = 600 * MS;
    t->hb_timeout_ns = 400 * MS;
}

/* path_in: dir/name into out. */
static void path_in(char *out, const char *dir, const char *name)
{
    int n = snprintf(out, PATH_CAP, "%s/%s", dir, name);

    assert(n > 0 && n < PATH_CAP);
}

/* ctx_open: a new private temporary folder with a run folder in it. */
static void ctx_open(ctx *c)
{
    const char *tmp = getenv("TMPDIR");
    int n = snprintf(c->dir, sizeof c->dir, "%s/sup-test.XXXXXX",
                     tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");

    assert(n > 0 && (size_t)n < sizeof c->dir);
    assert(mkdtemp(c->dir) != NULL);
    path_in(c->run_dir, c->dir, "run");
    assert(mkdir(c->run_dir, 0700) == 0);
    path_in(c->log, c->dir, "supervisor.out");
    path_in(c->err, c->dir, "supervisor.err");
}

/* rm_dir: remove a folder's plain files, then the folder. */
static void rm_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[PATH_CAP];

    assert(d != NULL);
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        path_in(p, dir, e->d_name);
        assert(unlink(p) == 0);
    }
    assert(closedir(d) == 0);
    assert(rmdir(dir) == 0);
}

/* ctx_close: remove everything the test made. */
static void ctx_close(ctx *c)
{
    rm_dir(c->run_dir);
    rm_dir(c->dir);
}

/* ev: the events file of the child called name. */
static const char *ev(const ctx *c, const char *name, char *buf)
{
    char file[64];

    (void)snprintf(file, sizeof file, "%s.ev", name);
    path_in(buf, c->dir, file);
    return buf;
}

/* count_fds: open descriptors below 1024. */
static int count_fds(void)
{
    int fd;
    int n = 0;

    for (fd = 0; fd < 1024; fd++) {
        n += fcntl(fd, F_GETFD) != -1;
    }
    return n;
}

/* read_file: the whole file into buf (NUL-terminated); "" if missing. */
static size_t read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n = 0;

    buf[0] = '\0';
    if (f == NULL) {
        assert(errno == ENOENT);
        return 0;
    }
    n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    assert(fclose(f) == 0);
    return n;
}

static char g_text[1 << 20];

/* has: 1 if line contains needle, where each '*' in needle matches any
 * text (the pieces must appear in order). */
static int has(const char *line, const char *needle)
{
    char piece[256];
    const char *at = line;

    while (*needle != '\0') {
        const char *star = strchr(needle, '*');
        size_t len = star != NULL ? (size_t)(star - needle) : strlen(needle);

        assert(len < sizeof piece);
        memcpy(piece, needle, len);
        piece[len] = '\0';
        at = strstr(at, piece);
        if (at == NULL) {
            return 0;
        }
        at += len;
        needle += len + (star != NULL);
    }
    return 1;
}

/* count_lines: lines of path containing every non-NULL needle. */
static int count_lines(const char *path, const char *a, const char *b)
{
    char *line;
    char *save = NULL;
    int n = 0;

    read_file(path, g_text, sizeof g_text);
    for (line = strtok_r(g_text, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
        n += has(line, a) && (b == NULL || has(line, b));
    }
    return n;
}

/* nth_line: the k-th (1-based) line containing a and b, copied to out;
 * 1 if found. */
static int nth_line(const char *path, const char *a, const char *b, int k,
                    char *out, size_t cap)
{
    char *line;
    char *save = NULL;

    read_file(path, g_text, sizeof g_text);
    for (line = strtok_r(g_text, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
        if (has(line, a) && (b == NULL || has(line, b)) &&
            --k == 0) {
            (void)snprintf(out, cap, "%s", line);
            return 1;
        }
    }
    return 0;
}

/* field: the unsigned number after key in line (key must be present). */
static uint64_t field(const char *line, const char *key)
{
    const char *p = strstr(line, key);

    assert(p != NULL);
    return strtoull(p + strlen(key), NULL, 10);
}

/* wait_lines: wait until count_lines reaches want; 1 if it did. */
static int wait_lines(const char *path, const char *a, const char *b,
                      int want, int timeout_ms)
{
    int waited;

    for (waited = 0; waited <= timeout_ms; waited += 10) {
        if (count_lines(path, a, b) >= want) {
            return 1;
        }
        sleep_ms(10);
    }
    return 0;
}

/* wait_pid: waitpid with a timeout; 1 and *status if pid ended. */
static int wait_pid(pid_t pid, int *status, int timeout_ms)
{
    int waited;

    for (waited = 0; waited <= timeout_ms; waited += 10) {
        pid_t r = waitpid(pid, status, WNOHANG);

        if (r == pid) {
            return 1;
        }
        assert(r == 0);
        sleep_ms(10);
    }
    return 0;
}

/* The fake-child registry file (see reap_lsan_strays), set in main. */
static char g_registry[PATH_CAP];

/* fake_registered: 1 if pid is in the fake-child registry, 0 if not,
 * -1 if the registry cannot be read. */
static int fake_registered(pid_t pid)
{
    FILE *f = fopen(g_registry, "r");
    long seen;
    int found = 0;

    if (f == NULL) {
        return -1;
    }
    while (!found && fscanf(f, "%ld", &seen) == 1) {
        found = seen == (long)pid;
    }
    assert(fclose(f) == 0);
    return found;
}

#if defined(__SANITIZE_ADDRESS__) && defined(__linux__)
static unsigned long g_lsan_strays;

/* reap_lsan_strays (ASan builds only).
 *
 * Why: LeakSanitizer's exit-time leak check runs in a tracer process
 * that the exiting program clones (it ptrace-attaches to its parent).
 * If the supervisor's stop SIGTERM ends a fake child during that check,
 * the tracer is orphaned and, because this test is a child subreaper,
 * becomes OUR child. It then either finishes and exits 0, or is killed
 * by the SIGKILL parent-death signal LeakSanitizer sets on it. Shown
 * directly: in a scratch harness the exiting ASan fake child's child was
 * named test-fake-child, was the fake's TracerPid, and after the SIGTERM
 * was reparented to the subreaper and exited 0 (none appeared in 200
 * tries with leak_check_at_exit=0); and an instrumented ASan run of this
 * suite caught one ending as killed by signal 9, unregistered.
 *
 * What is reaped: only a child that EXITED WITH STATUS 0 or was KILLED BY
 * SIGKILL, whose name is test-fake-child, and whose pid is NOT in the
 * fake-child registry (every fake child writes its pid there first thing
 * in main; a tracer is cloned at exit and never does). So a fake child
 * that ran and was leaked by the supervisor, a pre-exec child (it still
 * has this test's name), or any child that crashed, was killed by any
 * other signal or exited nonzero is left for the strict checks. If the
 * registry cannot be read, nothing is reaped.
 * Every copy of the fake child must keep a name starting
 * "test-fake-child". */
static void reap_lsan_strays(void)
{
    for (;;) {
        siginfo_t si;
        char path[64];
        char comm[64];
        int status;

        memset(&si, 0, sizeof si);
        if (waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) != 0 ||
            si.si_pid == 0 ||
            !((si.si_code == CLD_EXITED && si.si_status == 0) ||
              (si.si_code == CLD_KILLED && si.si_status == SIGKILL))) {
            return;
        }
        (void)snprintf(path, sizeof path, "/proc/%ld/comm", (long)si.si_pid);
        (void)read_file(path, comm, sizeof comm);
        if (strncmp(comm, "test-fake-child", 15) != 0 ||
            fake_registered(si.si_pid) != 0) {
            return;
        }
        assert(waitpid(si.si_pid, &status, 0) == si.si_pid);
        g_lsan_strays++;
    }
}
#define REAP_LSAN_STRAYS() reap_lsan_strays()
#else
#define REAP_LSAN_STRAYS() ((void)0)
#endif

/* wait_any: waitpid(-1) with a timeout; the pid, or 0 on timeout. */
static pid_t wait_any(int *status, int timeout_ms)
{
    int waited;

    for (waited = 0; waited <= timeout_ms; waited += 10) {
        pid_t r;
        siginfo_t si;

        REAP_LSAN_STRAYS();
        /* Reap exactly the child that was just looked at, so a stray
         * that exits right now cannot be returned in its place. */
        memset(&si, 0, sizeof si);
        if (waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) != 0) {
            assert(errno == ECHILD);
        } else if (si.si_pid != 0) {
            r = waitpid(si.si_pid, status, 0);
            assert(r == si.si_pid);
            return r;
        }
        sleep_ms(10);
    }
    return 0;
}

/* start_direct: fork and exec the fake child directly as this test's
 * own child ("exit 0" mode), with the registry when registered is 1 or
 * with no environment at all otherwise; or, when exec_it is 0, a child
 * that never execs and exits 0. Waits until it has exited, without
 * reaping it. */
static pid_t start_direct(const char *events, int exec_it, int registered)
{
    pid_t pid = fork();
    siginfo_t si;
    int waited;

    assert(pid >= 0);
    if (pid == 0) {
        char *args[] = {g_fake, (char *)events, "exit", "0", NULL};
        char *no_env[] = {NULL};

        if (exec_it && registered) {
            execv(g_fake, args);
        } else if (exec_it) {
            execve(g_fake, args, no_env);
        }
        _exit(exec_it ? 127 : 0);
    }
    for (waited = 0; waited <= WAIT_MS; waited += 10) {
        memset(&si, 0, sizeof si);
        assert(waitid(P_PID, (id_t)pid, &si,
                      WEXITED | WNOHANG | WNOWAIT) == 0);
        if (si.si_pid == pid) {
            assert(si.si_code == CLD_EXITED && si.si_status == 0);
            return pid;
        }
        sleep_ms(10);
    }
    assert(!"direct child did not exit");
    return -1;
}

/* start_direct_killed: exec the fake child ("run" mode) as this test's
 * own child, registered or with no environment, wait until it has
 * started, SIGKILL it and wait until it is a zombie (not reaped). */
static pid_t start_direct_killed(const char *events, int registered)
{
    pid_t pid = fork();
    siginfo_t si;
    int waited;

    assert(pid >= 0);
    if (pid == 0) {
        char *args[] = {g_fake, (char *)events, "run", NULL};
        char *no_env[] = {NULL};

        if (registered) {
            execv(g_fake, args);
        } else {
            execve(g_fake, args, no_env);
        }
        _exit(127);
    }
    assert(wait_lines(events, "start ", NULL, 1, WAIT_MS));
    assert(kill(pid, SIGKILL) == 0);
    for (waited = 0; waited <= WAIT_MS; waited += 10) {
        memset(&si, 0, sizeof si);
        assert(waitid(P_PID, (id_t)pid, &si,
                      WEXITED | WNOHANG | WNOWAIT) == 0);
        if (si.si_pid == pid) {
            assert(si.si_code == CLD_KILLED && si.si_status == SIGKILL);
            return pid;
        }
        sleep_ms(10);
    }
    assert(!"killed direct child did not end");
    return -1;
}

/* test_stray_filter: the ASan-only cleanup must leave a fake child that
 * really ran (registered), whether it exited 0 or was SIGKILLed, and a
 * child that never exec'd; it takes only an unregistered
 * test-fake-child that exited 0 or was SIGKILLed (the two ways a
 * LeakSanitizer tracer ends). In other builds the cleanup does nothing,
 * so all five stay for the test to reap. */
static void test_stray_filter(void)
{
    ctx c;
    char e[PATH_CAP];
    int status;
    pid_t pid;

    ctx_open(&c);
    (void)ev(&c, "d", e);

    pid = start_direct(e, 1, 1);           /* a real, registered child */
    REAP_LSAN_STRAYS();
    assert(waitpid(pid, &status, WNOHANG) == pid);
    assert(fake_registered(pid) == 1);

    pid = start_direct(e, 0, 0);           /* never exec'd */
    REAP_LSAN_STRAYS();
    assert(waitpid(pid, &status, WNOHANG) == pid);

    pid = start_direct(e, 1, 0);           /* exec'd, but unregistered */
    assert(fake_registered(pid) == 0);
    REAP_LSAN_STRAYS();
#if defined(__SANITIZE_ADDRESS__) && defined(__linux__)
    assert(waitpid(pid, &status, WNOHANG) == -1 && errno == ECHILD);
    assert(g_lsan_strays > 0);
    g_lsan_strays--;                       /* this one was planted */
#else
    assert(waitpid(pid, &status, WNOHANG) == pid);
#endif

    (void)ev(&c, "k1", e);
    pid = start_direct_killed(e, 1);       /* registered, SIGKILLed */
    REAP_LSAN_STRAYS();
    assert(waitpid(pid, &status, WNOHANG) == pid);

    (void)ev(&c, "k2", e);
    pid = start_direct_killed(e, 0);       /* unregistered, SIGKILLed */
    assert(fake_registered(pid) == 0);
    REAP_LSAN_STRAYS();
#if defined(__SANITIZE_ADDRESS__) && defined(__linux__)
    assert(waitpid(pid, &status, WNOHANG) == -1 && errno == ECHILD);
    assert(g_lsan_strays > 0);
    g_lsan_strays--;                       /* planted too */
#else
    assert(waitpid(pid, &status, WNOHANG) == pid);
#endif
    ctx_close(&c);
}

/* Set in the test before start_sup forks P: P ignores SIGHUP first, as
 * a supervisor started under nohup would. */
static int g_p_ignore_hup;
/* Likewise: P starts with SIGTERM blocked. */
static int g_p_block_term;

/*
 * p_signal_start: give P (the supervisor under test) a controlled signal
 * state instead of whatever this test program inherited. SIGHUP is SIG_DFL
 * (SIG_IGN if g_p_ignore_hup), SIGINT, SIGTERM, SIGCHLD and SIGPIPE are
 * SIG_DFL, and the mask is empty (only SIGTERM if g_p_block_term). Without
 * this, running the suite under nohup (SIGHUP inherited as ignored) or
 * with signals blocked changed what the tests checked. Returns 0, or -1.
 */
static int p_signal_start(void)
{
    static const int dfl_signals[] = {SIGINT, SIGTERM, SIGCHLD, SIGPIPE};
    struct sigaction sa;
    sigset_t mask;
    size_t i;

    memset(&sa, 0, sizeof sa);
    if (sigemptyset(&sa.sa_mask) != 0) {
        return -1;
    }
    sa.sa_handler = SIG_DFL;
    for (i = 0; i < sizeof dfl_signals / sizeof dfl_signals[0]; i++) {
        if (sigaction(dfl_signals[i], &sa, NULL) != 0) {
            return -1;
        }
    }
    sa.sa_handler = g_p_ignore_hup ? SIG_IGN : SIG_DFL;
    if (sigaction(SIGHUP, &sa, NULL) != 0 || sigemptyset(&mask) != 0 ||
        (g_p_block_term && sigaddset(&mask, SIGTERM) != 0) ||
        sigprocmask(SIG_SETMASK, &mask, NULL) != 0) {
        return -1;
    }
    return 0;
}

#ifdef __linux__
/* pkill_fake: SIGKILL every process whose events file is in c's folder
 * (only used when a test is about to fail). Returns how many. */
static int pkill_fake(const ctx *c)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    int n = 0;

    if (d == NULL) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        char path[64];
        char cmd[1024];
        size_t len;
        size_t i;
        long pid = strtol(e->d_name, NULL, 10);

        if (pid <= 1) {
            continue;
        }
        (void)snprintf(path, sizeof path, "/proc/%ld/cmdline", pid);
        len = read_file(path, cmd, sizeof cmd);
        for (i = 0; i + 1 < len; i++) {
            if (cmd[i] == '\0') {
                cmd[i] = ' ';
            }
        }
        if (strstr(cmd, "test-fake-child") != NULL &&
            strstr(cmd, c->dir) != NULL && kill((pid_t)pid, SIGKILL) == 0) {
            n++;
        }
    }
    (void)closedir(d);
    return n;
}
#endif

/* The test's own pid, for start_sup's parent-death check. */
static pid_t g_test_pid;

/* make_opts: parse "--run-dir RUN --simulated" plus the child words. */
static void make_opts(const ctx *c, char **child_words, supervisor_options *o)
{
    static char *args[96];
    int n = 0;
    int i;

    args[n++] = "plant-supervisor";
    args[n++] = "--run-dir";
    args[n++] = (char *)c->run_dir;
    args[n++] = "--simulated";
    for (i = 0; child_words[i] != NULL; i++) {
        assert(n < 95);
        args[n++] = child_words[i];
    }
    args[n] = NULL;
    assert(supervisor_parse_args(n, args, o, stderr) == SUPERVISOR_ARGS_RUN);
}

/*
 * start_sup: fork P running the supervisor with log c->log and stderr
 * c->err. P exits with the supervisor's status, or 82 if the supervisor
 * left a descriptor open (counted before and after the run).
 */
static pid_t start_sup(const ctx *c, const supervisor_options *o,
                       const supervisor_timing *t, const supervisor_sys *sys,
                       const char *log_path)
{
    pid_t pid = fork();

    assert(pid >= 0);
    if (pid == 0) {
        FILE *log = fopen(log_path, "a");
        int efd = open(c->err, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
                       0600);
        int before;
        int after;
        int rc;


        if (log == NULL || efd < 0 || dup2(efd, STDERR_FILENO) < 0 ||
            close(efd) != 0 || setpgid(0, 0) != 0 ||
            p_signal_start() != 0) {
            _exit(80);
        }
#ifdef __linux__
        /* If this test dies (a failed assertion), P stops its children
         * and exits instead of running on unsupervised. */
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 ||
            getppid() != g_test_pid) {
            _exit(81);
        }
#endif
        before = count_fds();
        rc = supervisor_run_sys(o, t, log, sys);
        after = count_fds();
        (void)fclose(log);   /* /dev/full makes this fail on purpose */
        _exit(after != before ? 82 : rc);
    }
    return pid;
}

/* stop_sup: SIGTERM P and return its wait status. */
static int stop_sup(pid_t pid)
{
    int status;

    assert(kill(pid, SIGTERM) == 0);
    assert(wait_pid(pid, &status, WAIT_MS));
    return status;
}

/* expect_clean_exit: P exited 0, said so, and left state=stopped. */
static void expect_clean_exit(const ctx *c, int status)
{
    char state[PATH_CAP];
    char text[256];

    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == 0);
    assert(count_lines(c->log, "event=supervisor_exit", "status=0") == 1);
    path_in(state, c->run_dir, SUPERVISOR_STATE_NAME);
    read_file(state, text, sizeof text);
    assert(strncmp(text, "state=stopped pid=", 18) == 0);
}

/* test_crash_restart: a crashing child is restarted with growing delays,
 * and the healthy sibling is never touched. */
static void test_crash_restart(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    char exit_line[1024];
    char sched[1024];
    char start[1024];
    static const uint64_t want_delay_ms[] = {50, 100, 200, 200};
    pid_t p;
    int k;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "abort", "--", "b", g_fake,
                         (char *)ev(&c, "b", b_ev), "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_exit * name=a ", NULL, 5, WAIT_MS));

    assert(count_lines(c.log, "event=supervisor_start", "hang_detection=none")
           == 1);
    assert(count_lines(c.log, "event=previous_run", "state=none") == 1);
    for (k = 1; k <= 4; k++) {
        uint64_t delay = want_delay_ms[k - 1] * MS;
        char attempt[32];

        assert(nth_line(c.log, "event=child_exit * name=a ", NULL, k,
                        exit_line, sizeof exit_line));
        assert(strstr(exit_line, " signal=6 ") != NULL);
        assert(strstr(exit_line, " end=crashed ") != NULL);
        assert(nth_line(c.log, "event=restart_scheduled * name=a ", NULL, k,
                        sched, sizeof sched));
        assert(field(sched, " failures=") == (uint64_t)k);
        assert(field(sched, " delay_ns=") == delay);
        assert(strstr(sched, " reset=0") != NULL);
        (void)snprintf(attempt, sizeof attempt, " attempt=%d", k + 1);
        assert(nth_line(c.log, "event=child_start * name=a ", attempt, 1,
                        start, sizeof start));
        /* No tight loop: the restart waited the full scheduled delay
         * after the exit was logged. */
        assert(field(start, " mono_ns=") >=
               field(exit_line, " mono_ns=") + delay);
    }
    /* The healthy child started once and was never restarted. */
    assert(count_lines(b_ev, "start ", NULL) == 1);
    assert(count_lines(c.log, "event=child_start * name=b ", NULL) == 1);
    assert(count_lines(c.log, "event=heartbeat", "hang_detection=none") >= 1);

    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_exit * name=b ", "end=stopped")
           == 1);
    assert(count_lines(b_ev, "term ", NULL) == 1);
    ctx_close(&c);
}

/* test_failure_bounded: a child that always exits 1 at once is restarted
 * only as often as the backoff allows over a fixed window. */
static void test_failure_bounded(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    pid_t p;
    int starts;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "exit", "1", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    sleep_ms(1200);
    expect_clean_exit(&c, stop_sup(p));

    /* Delays 50 + 100 + 200 + 200 ... ms: at most 1 + 2 + 5 starts fit in
     * 1.2 s (one more allowed for scheduling slack). A tight loop would
     * start it hundreds of times. */
    starts = count_lines(a_ev, "start ", NULL);
    assert(starts >= 3);
    assert(starts <= 9);
    assert(count_lines(c.log, "event=child_exit * name=a ", "end=failed")
           >= starts - 1);
    assert(count_lines(c.log, "event=restart_scheduled", "reset=1") == 0);
    ctx_close(&c);
}

/* test_backoff_reset: a run longer than reset_after_ns resets the count,
 * so the delay after it is the base again. */
static void test_backoff_reset(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char counter[PATH_CAP];
    char line[1024];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    path_in(counter, c.dir, "counter");
    {
        /* Starts 1-3 exit at once; start 4 runs 1300 ms (> 1000 ms). */
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "counter", counter, "1300", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=restart_scheduled * name=a ", NULL, 5,
                      WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));

    assert(nth_line(c.log, "event=restart_scheduled * name=a ", NULL, 3,
                    line, sizeof line));
    assert(field(line, " failures=") == 3);
    assert(field(line, " delay_ns=") == 200 * MS);
    assert(nth_line(c.log, "event=restart_scheduled * name=a ", NULL, 4,
                    line, sizeof line));
    assert(field(line, " failures=") == 1);
    assert(field(line, " delay_ns=") == 50 * MS);
    assert(strstr(line, " reset=1") != NULL);
    assert(nth_line(c.log, "event=child_exit * name=a ", NULL, 4, line,
                    sizeof line));
    assert(field(line, " runtime_ns=") >= 1000 * MS);
    assert(unlink(counter) == 0);
    ctx_close(&c);
}

/* test_config_errors: exit 2 and a missing program are not restarted;
 * a healthy sibling keeps running. */
static void test_config_errors(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char c_ev[PATH_CAP];
    char missing[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    path_in(missing, c.dir, "no-such-program");
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "exit", "2", "--", "b", missing,
                         "--", "c", g_fake, (char *)ev(&c, "c", c_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_gave_up", NULL, 2, WAIT_MS));
    sleep_ms(600);   /* many backoff periods: nothing may restart */

    assert(count_lines(a_ev, "start ", NULL) == 1);
    assert(count_lines(c.log, "event=child_exit * name=a ",
                       "end=config_error") == 1);
    assert(count_lines(c.log, "event=child_gave_up * name=a ",
                       "reason=config_error") == 1);
    assert(count_lines(c.log, "event=child_start_failed * name=b ",
                       "stage=exec errno=2 ") == 1);
    assert(count_lines(c.log, "event=child_start_failed * name=b ",
                       "permanent=1") == 1);
    assert(count_lines(c.log, "event=child_gave_up * name=b ",
                       "reason=start_config_error") == 1);
    assert(count_lines(c.log, "event=restart_scheduled", NULL) == 0);
    assert(count_lines(c_ev, "start ", NULL) == 1);
    assert(wait_lines(c.log, "event=heartbeat", "gave_up=2", 1, WAIT_MS));

    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c_ev, "term ", NULL) == 1);
    ctx_close(&c);
}

/* copy_file: copy from to to with mode 0700. */
static void copy_file(const char *from, const char *to)
{
    static char buf[1 << 16];
    int in = open(from, O_RDONLY | O_CLOEXEC);
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
    ssize_t n;

    assert(in >= 0 && out >= 0);
    while ((n = read(in, buf, sizeof buf)) > 0) {
        assert(write(out, buf, (size_t)n) == n);
    }
    assert(n == 0);
    assert(close(in) == 0 && close(out) == 0);
}

/* exec_gives_etxtbsy: 1 if this kernel refuses to exec a file that is
 * open for writing (the recoverable failure test_start_retry needs). */
static int exec_gives_etxtbsy(const char *prog)
{
    int status;
    pid_t pid = fork();

    assert(pid >= 0);
    if (pid == 0) {
        char *argv[] = {(char *)prog, NULL};

        execv(prog, argv);
        _exit(errno == ETXTBSY ? 0 : 1);
    }
    assert(waitpid(pid, &status, 0) == pid);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* hold_open: fork a process that keeps prog open for writing until it
 * gets SIGTERM; returns its pid once the file is open. Holding it in a
 * separate process means no supervisor inherits the descriptor. */
static pid_t hold_open(const char *prog)
{
    int ready[2];
    char b = 0;
    pid_t pid;

    assert(pipe(ready) == 0);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int fd = open(prog, O_WRONLY | O_CLOEXEC);

        if (fd < 0 || write(ready[1], "r", 1) != 1) {
            _exit(71);
        }
        for (;;) {
            pause();
        }
    }
    assert(close(ready[1]) == 0);
    assert(read(ready[0], &b, 1) == 1 && b == 'r');
    assert(close(ready[0]) == 0);
    return pid;
}

/* release: end the holder started by hold_open. */
static void release(pid_t holder)
{
    int status;

    assert(kill(holder, SIGTERM) == 0);
    assert(waitpid(holder, &status, 0) == holder);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
}

/* test_start_retry: an exec failure that can clear by itself (ETXTBSY:
 * the program file is still open for writing) is retried with backoff,
 * not abandoned, and the child starts once the file is closed. */
static void test_start_retry(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char prog[PATH_CAP];
    pid_t p;
    pid_t holder;

    ctx_open(&c);
    fast_timing(&t);
    path_in(prog, c.dir, "test-fake-child-copy");
    copy_file(g_fake, prog);
    holder = hold_open(prog);
    if (!exec_gives_etxtbsy(prog)) {
        puts("test_start_retry: SKIPPED, execv of a program open for "
             "writing did not fail with ETXTBSY here (kernel behavior, or "
             "Valgrind, which cannot continue after a failed execve)");
        release(holder);
        assert(unlink(prog) == 0);
        ctx_close(&c);
        return;
    }
    {
        char *words[] = {"--", "a", prog, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_start_failed * name=a ",
                      "permanent=0", 3, WAIT_MS));
    assert(count_lines(c.log, "event=child_start_failed * name=a ",
                       "stage=exec errno=26 ") >= 3);
    assert(count_lines(c.log, "event=child_gave_up", NULL) == 0);
    release(holder);
    assert(wait_lines(c.log, "event=child_start * name=a ", NULL, 1,
                      WAIT_MS));
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));

    expect_clean_exit(&c, stop_sup(p));
    assert(unlink(prog) == 0);
    ctx_close(&c);
}

/* test_unexpected_exit_zero: exit 0 that nobody asked for is restarted. */
static void test_unexpected_exit_zero(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "exit", "0", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 3, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_exit * name=a ",
                       "end=exited_unexpectedly") >= 2);
    ctx_close(&c);
}

/* test_stop_order: SIGTERM stops the others first, then :last, and every
 * ending is logged as a requested stop. */
static void test_stop_order(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char line[1024];
    uint64_t light_term;
    uint64_t soil_term;
    uint64_t hub_term;
    uint64_t soil_exit;
    uint64_t light_exit;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "light", g_fake, (char *)ev(&c, "l", l_ev),
                         "run", "--", "hub:last", g_fake,
                         (char *)ev(&c, "h", h_ev), "run", "--", "soil",
                         g_fake, (char *)ev(&c, "s", s_ev), "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_start", NULL, 3, WAIT_MS));
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(l_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(s_ev, "start ", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));

    assert(count_lines(c.log, "event=stop_requested", "signal=15") == 1);
    assert(nth_line(l_ev, "term ", NULL, 1, line, sizeof line));
    light_term = strtoull(strrchr(line, ' ') + 1, NULL, 10);
    assert(nth_line(s_ev, "term ", NULL, 1, line, sizeof line));
    soil_term = strtoull(strrchr(line, ' ') + 1, NULL, 10);
    assert(nth_line(h_ev, "term ", NULL, 1, line, sizeof line));
    hub_term = strtoull(strrchr(line, ' ') + 1, NULL, 10);
    assert(nth_line(c.log, "event=child_exit * name=light ", "end=stopped", 1,
                    line, sizeof line));
    light_exit = field(line, " mono_ns=");
    assert(nth_line(c.log, "event=child_exit * name=soil ", "end=stopped", 1,
                    line, sizeof line));
    soil_exit = field(line, " mono_ns=");
    assert(nth_line(c.log, "event=child_term * name=hub ", "group=last", 1,
                    line, sizeof line));
    /* The hub got SIGTERM only after both capture stand-ins had exited. */
    assert(field(line, " mono_ns=") >= light_exit);
    assert(field(line, " mono_ns=") >= soil_exit);
    assert(hub_term > light_term && hub_term > soil_term);
    assert(count_lines(c.log, "event=child_exit * name=hub ", "end=stopped")
           == 1);
    assert(count_lines(c.log, "event=child_kill", NULL) == 0);
    assert(count_lines(c.log, "event=restart_scheduled", NULL) == 0);
    ctx_close(&c);
}

/* term_ns: the time on the "term" line of an events file. */
static uint64_t term_ns(const char *events)
{
    char line[256];

    assert(nth_line(events, "term ", NULL, 1, line, sizeof line));
    return strtoull(strrchr(line, ' ') + 1, NULL, 10);
}

/* child_pid: the pid on the first child_start line for name. */
static pid_t child_pid(const ctx *c, const char *name)
{
    char needle[64];
    char line[1024];

    (void)snprintf(needle, sizeof needle, " name=%s ", name);
    assert(nth_line(c->log, "event=child_start ", needle, 1, line,
                    sizeof line));
    return (pid_t)field(line, " pid=");
}

/* expect_ordered_stop: every child ended as a requested stop after the
 * supervisor's own SIGTERM (its "term" line), the hub after both
 * captures had exited, and nothing was restarted or counted as a
 * failure during the shutdown. */
static void expect_ordered_stop(const ctx *c, const char *l_ev,
                                const char *s_ev, const char *h_ev)
{
    char line[1024];
    uint64_t light_exit;
    uint64_t soil_exit;

    assert(count_lines(l_ev, "term ", NULL) == 1);
    assert(count_lines(s_ev, "term ", NULL) == 1);
    assert(count_lines(h_ev, "term ", NULL) == 1);
    assert(count_lines(c->log, "event=child_exit ", "end=stopped") == 3);
    assert(count_lines(c->log, "event=child_exit ", "end=crashed") == 0);
    assert(count_lines(c->log, "event=child_exit ",
                       "end=exited_unexpectedly") == 0);
    assert(count_lines(c->log, "event=restart_scheduled", NULL) == 0);
    assert(count_lines(c->log, "event=restart_cancelled", NULL) == 0);
    assert(count_lines(c->log, "event=child_start ", NULL) == 3);
    assert(nth_line(c->log, "event=child_exit * name=light ", NULL, 1, line,
                    sizeof line));
    light_exit = field(line, " mono_ns=");
    assert(nth_line(c->log, "event=child_exit * name=soil ", NULL, 1, line,
                    sizeof line));
    soil_exit = field(line, " mono_ns=");
    assert(nth_line(c->log, "event=child_term * name=hub ", "group=last", 1,
                    line, sizeof line));
    assert(field(line, " mono_ns=") >= light_exit);
    assert(field(line, " mono_ns=") >= soil_exit);
    assert(term_ns(h_ev) > term_ns(l_ev) && term_ns(h_ev) > term_ns(s_ev));
}

/* start_three: light, soil and hub:last stand-ins, all running. */
static pid_t start_three(ctx *c, supervisor_options *o,
                         const supervisor_timing *t, char *l_ev, char *s_ev,
                         char *h_ev)
{
    pid_t p;
    char *words[] = {"--", "light", g_fake, (char *)ev(c, "l", l_ev), "run",
                     "--", "soil", g_fake, (char *)ev(c, "s", s_ev), "run",
                     "--", "hub:last", g_fake, (char *)ev(c, "h", h_ev),
                     "run", NULL};

    make_opts(c, words, o);
    p = start_sup(c, o, t, &supervisor_real_sys, c->log);
    assert(wait_lines(l_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(s_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    return p;
}

/*
 * test_hub_listed_first: the deployed order (deploy/systemd): hub:last is
 * listed FIRST, so it is started before the captures (children start in
 * the order given), which narrows the window in which a capture's first
 * reading finds no hub socket. ":last" still makes it stop AFTER both
 * captures have exited. Starting first does not make the hub ready
 * first: that is not checked here, and is not guaranteed.
 */
static void test_hub_listed_first(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char line[1024];
    uint64_t hub_start;
    uint64_t light_start;
    uint64_t soil_start;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "hub:last", g_fake, (char *)ev(&c, "h", h_ev),
                         "run",
                         "--", "light", g_fake, (char *)ev(&c, "l", l_ev),
                         "run",
                         "--", "soil", g_fake, (char *)ev(&c, "s", s_ev),
                         "run", NULL};

        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(l_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(s_ev, "start ", NULL, 1, WAIT_MS));
    /* started in the order given: the hub first */
    assert(nth_line(c.log, "event=child_start ", NULL, 1, line,
                    sizeof line));
    assert(strstr(line, " name=hub ") != NULL);
    hub_start = field(line, " mono_ns=");
    assert(nth_line(c.log, "event=child_start * name=light ", NULL, 1, line,
                    sizeof line));
    light_start = field(line, " mono_ns=");
    assert(nth_line(c.log, "event=child_start * name=soil ", NULL, 1, line,
                    sizeof line));
    soil_start = field(line, " mono_ns=");
    assert(hub_start <= light_start && light_start <= soil_start);
    /* stopped as :last: after both captures have exited */
    expect_clean_exit(&c, stop_sup(p));
    expect_ordered_stop(&c, l_ev, s_ev, h_ev);
    ctx_close(&c);
}

/* test_terminal_interrupt: Ctrl-C at a terminal sends SIGINT to the
 * whole foreground process group. Only the supervisor may get it (the
 * children are in their own groups); it then stops the captures before
 * the hub, with no restarts. */
static void test_terminal_interrupt(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    int status;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    p = start_three(&c, &o, &t, l_ev, s_ev, h_ev);
    assert(kill(-p, SIGINT) == 0);          /* the whole group, as a tty */
    assert(wait_pid(p, &status, WAIT_MS));
    expect_clean_exit(&c, status);
    assert(count_lines(c.log, "event=stop_requested", "signal=2") == 1);
    expect_ordered_stop(&c, l_ev, s_ev, h_ev);
    ctx_close(&c);
}

#ifdef __linux__

/* is_zombie: 1 once pid has exited but its parent has not reaped it. */
static int is_zombie(pid_t pid)
{
    char path[64];
    char text[512];
    const char *close_paren;

    (void)snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
    if (read_file(path, text, sizeof text) == 0) {
        return 0;
    }
    close_paren = strrchr(text, ')');
    return close_paren != NULL && close_paren[1] == ' ' &&
           close_paren[2] == 'Z';
}

/* test_group_sigterm: the supervisor and every child get SIGTERM
 * together (what systemd's default KillMode=control-group does). The
 * supervisor is frozen (SIGSTOP) until the children have exited, so when
 * it resumes, their exits and its own stop request are pending at once.
 * Because the stop is noted before reaping, every exit is a requested
 * stop and nothing is restarted, not even briefly. */
static void test_group_sigterm(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    const char *names[] = {"light", "soil", "hub"};
    pid_t kids[3];
    int status;
    int waited;
    int i;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    p = start_three(&c, &o, &t, l_ev, s_ev, h_ev);
    assert(wait_lines(c.log, "event=heartbeat", NULL, 1, WAIT_MS));
    for (i = 0; i < 3; i++) {
        kids[i] = child_pid(&c, names[i]);
    }
    assert(kill(p, SIGSTOP) == 0);
    for (i = 0; i < 3; i++) {
        assert(kill(kids[i], SIGTERM) == 0);
    }
    for (i = 0; i < 3; i++) {
        for (waited = 0; !is_zombie(kids[i]); waited += 10) {
            assert(waited <= WAIT_MS);
            sleep_ms(10);
        }
    }
    assert(kill(p, SIGTERM) == 0);
    assert(kill(p, SIGCONT) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    expect_clean_exit(&c, status);
    assert(count_lines(c.log, "event=child_exit ", "end=stopped") == 3);
    assert(count_lines(c.log, "event=child_exit ",
                       "end=exited_unexpectedly") == 0);
    assert(count_lines(c.log, "event=restart_scheduled", NULL) == 0);
    assert(count_lines(c.log, "event=restart_cancelled", NULL) == 0);
    assert(count_lines(c.log, "event=child_start ", NULL) == 3);
    ctx_close(&c);
}

#endif

/* test_restart_after_program_missing: a program that already ran is
 * renamed away during the backoff (as a rebuild does) and put back. The
 * ENOENT on the restart is logged as likely_config=1 but retried, and
 * the child runs again once the file is back. */
static void test_restart_after_program_missing(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char prog[PATH_CAP];
    char away[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    t.backoff_base_ns = 500 * MS;   /* time to rename before the restart */
    t.backoff_cap_ns = 1000 * MS;
    path_in(prog, c.dir, "test-fake-child-copy");
    path_in(away, c.dir, "test-fake-child-away");
    copy_file(g_fake, prog);
    {
        char *words[] = {"--", "a", prog, (char *)ev(&c, "a", a_ev), "exit",
                         "1", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_exit * name=a ", NULL, 1, WAIT_MS));
    assert(rename(prog, away) == 0);
    assert(wait_lines(c.log, "event=child_start_failed * name=a ",
                      "likely_config=1 permanent=0 ran_before=1", 1,
                      WAIT_MS));
    assert(count_lines(c.log, "event=child_start_failed * name=a ",
                       "stage=exec errno=2 ") >= 1);
    assert(count_lines(c.log, "event=child_gave_up", NULL) == 0);
    assert(rename(away, prog) == 0);
    assert(wait_lines(a_ev, "start ", NULL, 2, WAIT_MS));

    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_gave_up", NULL) == 0);
    assert(unlink(prog) == 0);
    ctx_close(&c);
}

/* test_once: a child marked :once is never restarted (the systemd unit
 * no longer uses it for plant-hub); its sibling is unaffected. */
static void test_once(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:once", g_fake, (char *)ev(&c, "a", a_ev),
                         "abort", "--", "b", g_fake,
                         (char *)ev(&c, "b", b_ev), "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_not_restarted * name=a ",
                      "reason=once", 1, WAIT_MS));
    sleep_ms(400);   /* several backoff periods */
    assert(count_lines(a_ev, "start ", NULL) == 1);
    assert(count_lines(c.log, "event=child_exit * name=a ", "end=crashed")
           == 1);
    assert(count_lines(c.log, "event=restart_scheduled", NULL) == 0);
    assert(wait_lines(c.log, "event=heartbeat", "gave_up=1", 1, WAIT_MS));
    assert(count_lines(b_ev, "start ", NULL) == 1);
    expect_clean_exit(&c, stop_sup(p));
    ctx_close(&c);
}

/* test_wakeups_on_time: with a 5 s heartbeat, restarts and stop-time
 * SIGKILLs must still happen on their own deadlines, not at the next
 * heartbeat (upper bounds, with 1 s of slack). */
static void test_wakeups_on_time(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char exit_line[1024];
    char start[1024];
    char term[1024];
    char kill_line[1024];
    const char *names[] = {"b", "hub"};
    pid_t p;
    int k;

    ctx_open(&c);
    fast_timing(&t);
    t.heartbeat_ns = 5000 * MS;
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "exit",
                         "1", "--", "b", g_fake, (char *)ev(&c, "b", b_ev),
                         "ignore-term", "--", "hub:last", g_fake,
                         (char *)ev(&c, "h", h_ev), "ignore-term", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 3, WAIT_MS));
    for (k = 1; k <= 2; k++) {
        char attempt[32];

        assert(nth_line(c.log, "event=child_exit * name=a ", NULL, k,
                        exit_line, sizeof exit_line));
        (void)snprintf(attempt, sizeof attempt, " attempt=%d", k + 1);
        assert(nth_line(c.log, "event=child_start * name=a ", attempt, 1,
                        start, sizeof start));
        assert(field(start, " mono_ns=") <= field(exit_line, " mono_ns=") +
               (k == 1 ? 50 : 100) * MS + 1000 * MS);
    }
    assert(wait_lines(b_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    for (k = 0; k < 2; k++) {
        char needle[32];

        (void)snprintf(needle, sizeof needle, " name=%s ", names[k]);
        assert(nth_line(c.log, "event=child_term ", needle, 1, term,
                        sizeof term));
        assert(nth_line(c.log, "event=child_kill ", needle, 1, kill_line,
                        sizeof kill_line));
        assert(field(kill_line, " mono_ns=") <= field(term, " mono_ns=") +
               300 * MS + 1000 * MS);
    }
    ctx_close(&c);
}

static int g_pselect_calls;
static int g_pselect_fail_at;

/* failing_pselect: the real pselect until call g_pselect_fail_at, which
 * fails with EIO (in P, the forked supervisor process). */
static int failing_pselect(int nfds, fd_set *r, fd_set *w, fd_set *e,
                           const struct timespec *timeout,
                           const sigset_t *mask)
{
    if (++g_pselect_calls >= g_pselect_fail_at) {
        errno = EIO;
        return -1;
    }
    return pselect(nfds, r, w, e, timeout, mask);
}

/* test_fatal_error: a failed wait is fatal. The children are still
 * stopped in order, the marker stays at state=running (so the next start
 * logs an unclean run), and the exit status is 1. */
static void test_fatal_error(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    supervisor_sys sys = supervisor_real_sys;
    char a_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char state[PATH_CAP];
    char text[256];
    int status;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    sys.pselect = failing_pselect;
    g_pselect_calls = 0;
    g_pselect_fail_at = 3;
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         "--", "hub:last", g_fake, (char *)ev(&c, "h", h_ev),
                         "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &sys, c.log);
    assert(wait_pid(p, &status, WAIT_MS));
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    assert(count_lines(c.log, "event=pselect_failed", "errno=5 ") == 1);
    assert(count_lines(c.log, "event=emergency_stop", "reason=fatal_error")
           == 1);
    /* The supervisor itself stopped and reaped both, in order, before
     * exiting: not the parent-death signal after it was gone. */
    assert(count_lines(c.log, "event=child_term * name=a ", "group=first")
           == 1);
    assert(count_lines(c.log, "event=child_term * name=hub ", "group=last")
           == 1);
    assert(count_lines(c.log, "event=child_exit * name=a ", "end=stopped")
           == 1);
    assert(count_lines(c.log, "event=child_exit * name=hub ", "end=stopped")
           == 1);
    assert(count_lines(c.log, "event=child_exit ", "runtime_ns=0 ") == 0);
    assert(count_lines(a_ev, "term ", NULL) == 1);
    assert(count_lines(h_ev, "term ", NULL) == 1);
    assert(term_ns(h_ev) > term_ns(a_ev));
    assert(count_lines(c.log, "event=supervisor_exit", "status=1") == 1);
    /* Neither child was left for this test (the subreaper) to reap. */
    assert(waitpid(child_pid(&c, "a"), &status, WNOHANG) == -1 &&
           errno == ECHILD);
    assert(waitpid(child_pid(&c, "hub"), &status, WNOHANG) == -1 &&
           errno == ECHILD);
    path_in(state, c.run_dir, SUPERVISOR_STATE_NAME);
    read_file(state, text, sizeof text);
    assert(strncmp(text, "state=running pid=", 18) == 0);
    ctx_close(&c);
}

/* test_sighup_stop: SIGHUP (the terminal closed) is an ordered stop.
 * P starts with SIGHUP at SIG_DFL (p_signal_start), whatever this test
 * program inherited, so this also passes when the suite runs under nohup. */
static void test_sighup_stop(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    int status;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    p = start_three(&c, &o, &t, l_ev, s_ev, h_ev);
    assert(kill(p, SIGHUP) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    expect_clean_exit(&c, status);
    assert(count_lines(c.log, "event=stop_requested", "signal=1") == 1);
    expect_ordered_stop(&c, l_ev, s_ev, h_ev);
    ctx_close(&c);
}

/* test_sighup_inherited_ignore: a supervisor that inherits SIGHUP as
 * SIG_IGN (started under nohup) keeps ignoring it: supervision goes on. */
static void test_sighup_inherited_ignore(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char l_ev[PATH_CAP];
    char s_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    int status;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    g_p_ignore_hup = 1;
    p = start_three(&c, &o, &t, l_ev, s_ev, h_ev);
    g_p_ignore_hup = 0;
    assert(kill(p, SIGHUP) == 0);
    sleep_ms(300);
    assert(waitpid(p, &status, WNOHANG) == 0);   /* still supervising */
    assert(count_lines(c.log, "event=stop_requested", NULL) == 0);
    expect_clean_exit(&c, stop_sup(p));
    expect_ordered_stop(&c, l_ev, s_ev, h_ev);
    ctx_close(&c);
}

/* test_term_blocked_at_start: a supervisor started with SIGTERM blocked
 * still gives its children SIGTERM unblocked, and still stops them. */
static void test_term_blocked_at_start(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char a_log[PATH_CAP];
    char text[4096];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    path_in(a_log, c.run_dir, "a.log");
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "report", NULL};
        make_opts(&c, words, &o);
    }
    g_p_block_term = 1;
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    g_p_block_term = 0;
    assert(wait_lines(a_log, "stderr line from", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    read_file(a_log, text, sizeof text);
    assert(strstr(text, "\nblocked=0\n") != NULL);
    assert(count_lines(c.log, "event=child_exit * name=a ", "end=stopped")
           == 1);
    assert(count_lines(c.log, "event=child_kill", NULL) == 0);
    ctx_close(&c);
}

/* test_closed_output_pipe: stdout and stderr both go to a pipe whose
 * reader has gone. Every log write fails with EPIPE; the supervisor must
 * still supervise, stop its child on SIGTERM and exit 1, not die of
 * SIGPIPE (the final stderr report used to come after SIGPIPE's default
 * action was restored). */
static void test_closed_output_pipe(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    int fds[2];
    int status;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    assert(pipe(fds) == 0);
    p = fork();
    assert(p >= 0);
    if (p == 0) {
        if (close(fds[0]) != 0 || dup2(fds[1], STDOUT_FILENO) < 0 ||
            dup2(fds[1], STDERR_FILENO) < 0 || close(fds[1]) != 0 ||
            setpgid(0, 0) != 0) {
            _exit(80);
        }
        _exit(supervisor_run_sys(&o, &t, stdout, &supervisor_real_sys));
    }
    assert(close(fds[0]) == 0 && close(fds[1]) == 0);   /* no reader */
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));
    assert(kill(p, SIGTERM) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    assert(count_lines(a_ev, "term ", NULL) == 1);
    ctx_close(&c);
}

/* test_stop_timeout: a child ignoring SIGTERM is killed after the stop
 * limit, in each group, and the supervisor still stops cleanly. */
static void test_stop_timeout(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char term[1024];
    char kill_line[1024];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "ignore-term", "--", "hub:last", g_fake,
                         (char *)ev(&c, "h", h_ev), "ignore-term", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));

    assert(nth_line(c.log, "event=child_term * name=a ", NULL, 1, term,
                    sizeof term));
    assert(nth_line(c.log, "event=child_kill * name=a ", NULL, 1, kill_line,
                    sizeof kill_line));
    assert(field(kill_line, " mono_ns=") >= field(term, " mono_ns=") +
           300 * MS);
    assert(count_lines(c.log, "event=child_exit * name=a ",
                       "end=killed_after_timeout") == 1);
    assert(nth_line(c.log, "event=child_term * name=hub ", NULL, 1, term,
                    sizeof term));
    assert(nth_line(c.log, "event=child_kill * name=hub ", NULL, 1, kill_line,
                    sizeof kill_line));
    assert(field(kill_line, " mono_ns=") >= field(term, " mono_ns=") +
           300 * MS);
    assert(count_lines(c.log, "event=child_exit * name=hub ",
                       "end=killed_after_timeout") == 1);
    ctx_close(&c);
}

/* test_child_environment: what a child inherits: only fds 0-2, /dev/null
 * on stdin, its appended log on stdout and stderr, no blocked signals,
 * and the default SIGPIPE. */
static void test_child_environment(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char a_log[PATH_CAP];
    char text[4096];
    pid_t p;
    FILE *f;

    ctx_open(&c);
    fast_timing(&t);
    path_in(a_log, c.run_dir, "a.log");
    f = fopen(a_log, "w");
    assert(f != NULL && fputs("line from an earlier run\n", f) >= 0 &&
           fclose(f) == 0);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "report", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_log, "stderr line from", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));

    read_file(a_log, text, sizeof text);
    assert(strncmp(text, "line from an earlier run\n", 25) == 0);
    assert(strstr(text, "\nfds 0 1 2\n") != NULL);
    assert(strstr(text, "\nblocked=0\n") != NULL);
    assert(strstr(text, "\nsigpipe=default\n") != NULL);
    assert(strstr(text, "\nstdin=eof\n") != NULL);
    ctx_close(&c);
}

/* test_lock_busy: a second supervisor on the same run folder exits 1,
 * starts nothing, and leaves the state marker byte-for-byte unchanged. */
static void test_lock_busy(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char state[PATH_CAP];
    char log2[PATH_CAP];
    char before[256];
    char after[256];
    pid_t p;
    pid_t p2;
    int status;

    ctx_open(&c);
    fast_timing(&t);
    path_in(state, c.run_dir, SUPERVISOR_STATE_NAME);
    path_in(log2, c.dir, "second.out");
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));
    read_file(state, before, sizeof before);
    assert(strncmp(before, "state=running pid=", 18) == 0);

    p2 = start_sup(&c, &o, &t, &supervisor_real_sys, log2);
    assert(wait_pid(p2, &status, WAIT_MS));
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    assert(count_lines(log2, "event=lock_busy", NULL) == 1);
    assert(count_lines(log2, "event=previous_run", NULL) == 0);
    assert(count_lines(log2, "event=state_written", NULL) == 0);
    assert(count_lines(log2, "event=child_start", NULL) == 0);
    assert(count_lines(log2, "event=supervisor_exit", "status=1") == 1);
    read_file(state, after, sizeof after);
    assert(strcmp(before, after) == 0);
    assert(count_lines(a_ev, "start ", NULL) == 1);

    expect_clean_exit(&c, stop_sup(p));
    assert(unlink(log2) == 0);
    ctx_close(&c);
}

/* test_state_marker: none, then clean_stop, and a malformed marker is
 * reported as unknown (never trusted). */
static void test_state_marker(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char state[PATH_CAP];
    pid_t p;
    FILE *f;

    ctx_open(&c);
    fast_timing(&t);
    path_in(state, c.run_dir, SUPERVISOR_STATE_NAME);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=previous_run", "state=none") == 1);

    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 2, WAIT_MS));
    assert(stop_sup(p) == 0);
    assert(count_lines(c.log, "event=previous_run", "state=clean_stop")
           == 1);

    f = fopen(state, "w");
    assert(f != NULL && fputs("state=running pid=x\n", f) >= 0 &&
           fclose(f) == 0);
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 3, WAIT_MS));
    assert(stop_sup(p) == 0);
    assert(count_lines(c.log, "event=previous_run",
                       "state=unknown reason=malformed") == 1);
    ctx_close(&c);
}

/* test_log_failure: a text log that cannot be written does not stop
 * supervision: the crashing child is still restarted, stderr says so
 * once, and the final exit status is 1. */
static void test_log_failure(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    char text[2048];
    pid_t p;
    int status;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "abort", "--", "b", g_fake,
                         (char *)ev(&c, "b", b_ev), "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, "/dev/full");
    assert(wait_lines(a_ev, "start ", NULL, 3, WAIT_MS));
    status = stop_sup(p);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    assert(count_lines(b_ev, "term ", NULL) == 1);
    read_file(c.err, text, sizeof text);
    assert(count_lines(c.err, "writing the text log failed", NULL) == 1);
    assert(strstr(text, "text log write(s) failed") != NULL);
    ctx_close(&c);
}

/* fake_sys for supervisor_child_guard. */
typedef struct {
    int calls;
    int hook_at;
    int set_at;
    int set_result;
    int set_errno;
    pid_t ppid;
} guard_fake;

static guard_fake g_guard;

/*
 * guard_hook, guard_set, guard_getppid: the fake child-guard steps.
 * guard_hook and guard_set record their call order in g_guard (the test
 * checks the hook runs before the death signal is set); guard_set returns
 * the scripted result and errno, and guard_getppid the scripted parent PID.
 */
static void guard_hook(void *ctx_ptr)
{
    (void)ctx_ptr;
    g_guard.hook_at = ++g_guard.calls;
}

static int guard_set(int sig)
{
    assert(sig == SIGTERM);
    g_guard.set_at = ++g_guard.calls;
    errno = g_guard.set_errno;
    return g_guard.set_result;
}

static pid_t guard_getppid(void)
{
    return g_guard.ppid;
}

/* test_child_guard: the hook runs before the death signal is set, and
 * the parent check comes after it; ENOSYS is tolerated, other errors
 * are not. */
static void test_child_guard(void)
{
    supervisor_sys sys = {guard_set, guard_getppid, guard_hook, NULL,
                          pselect, read};

    memset(&g_guard, 0, sizeof g_guard);
    g_guard.ppid = 42;
    assert(supervisor_child_guard(42, &sys) == 0);
    assert(g_guard.hook_at == 1 && g_guard.set_at == 2);

    g_guard.ppid = 1;
    assert(supervisor_child_guard(42, &sys) == 1);

    g_guard.ppid = 42;
    g_guard.set_result = -1;
    g_guard.set_errno = ENOSYS;
    assert(supervisor_child_guard(42, &sys) == 0);
    g_guard.ppid = 1;
    assert(supervisor_child_guard(42, &sys) == 1);

    g_guard.ppid = 42;
    g_guard.set_errno = EPERM;
    assert(supervisor_child_guard(42, &sys) == -1);
    assert(errno == EPERM);
}

#ifdef __linux__

/* reap_orphan: wait (with a timeout) for one child that was reparented
 * to this test; it must have exited 0 after logging SIGTERM. Returns 1
 * if it did, 0 on timeout. */
static int reap_orphan(pid_t pid)
{
    int waited;

    for (waited = 0; waited <= WAIT_MS; waited += 10) {
        int status;
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
            return 1;
        }
        assert(r == 0);
        sleep_ms(10);
    }
    return 0;
}

/* test_supervisor_killed: SIGKILL on the supervisor makes every child
 * get SIGTERM (parent-death signal), and the next supervisor logs an
 * unclean previous run with the same boot ID. */
static void test_supervisor_killed(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char h_ev[PATH_CAP];
    char line[1024];
    char want[64];
    pid_t p;
    pid_t killed;
    pid_t a_pid;
    pid_t hub_pid;
    int status;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         "--", "hub:last", g_fake, (char *)ev(&c, "h", h_ev),
                         "run", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 1, WAIT_MS));
    assert(wait_lines(h_ev, "start ", NULL, 1, WAIT_MS));
    killed = p;
    a_pid = child_pid(&c, "a");
    hub_pid = child_pid(&c, "hub");
    assert(kill(p, SIGKILL) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    /* Both children were reparented to this subreaper and ended on the
     * death signal, not left running unsupervised. */
    assert(reap_orphan(a_pid) && reap_orphan(hub_pid));
    assert(count_lines(a_ev, "term ", NULL) == 1);
    assert(count_lines(h_ev, "term ", NULL) == 1);

    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_ev, "start ", NULL, 2, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(nth_line(c.log, "event=previous_run", "state=unclean", 1, line,
                    sizeof line));
    (void)snprintf(want, sizeof want, " previous_pid=%ld ", (long)killed);
    assert(strstr(line, want) != NULL);
    assert(strstr(line, " same_boot=yes ") != NULL);
    assert(strstr(line, " cause=unknown ") != NULL);
    ctx_close(&c);
}

/* race hook state: the child signals it reached the window, then waits
 * until the test lets it go on. */
typedef struct {
    int ready_w;
    int go_r;
} race_ctx;

/* race_hook: tell the test the child is inside the window, then wait. */
static void race_hook(void *ctx_ptr)
{
    race_ctx *r = ctx_ptr;
    char b = 'r';

    if (write(r->ready_w, &b, 1) != 1 || read(r->go_r, &b, 1) != 1) {
        _exit(70);
    }
}

/* test_parent_death_race: the supervisor dies after fork but BEFORE the
 * child sets its death signal. The child must notice (getppid) and exit
 * SUPERVISOR_ORPHAN_EXIT_STATUS without ever running the program. */
static void test_parent_death_race(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    int ready[2];
    int go[2];
    race_ctx rc;
    supervisor_sys sys = supervisor_real_sys;
    pid_t p;
    pid_t orphan;
    int status;
    char b;

    ctx_open(&c);
    fast_timing(&t);
    assert(pipe(ready) == 0 && pipe(go) == 0);
    rc.ready_w = ready[1];
    rc.go_r = go[0];
    sys.before_parent_death = race_hook;
    sys.hook_ctx = &rc;
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &sys, c.log);
    assert(read(ready[0], &b, 1) == 1);     /* the child is in the window */
    assert(kill(p, SIGKILL) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    assert(WIFSIGNALED(status));
    assert(write(go[1], &b, 1) == 1);       /* let the child go on */

    orphan = wait_any(&status, WAIT_MS);
    assert(orphan > 0);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == SUPERVISOR_ORPHAN_EXIT_STATUS);
    assert(count_lines(a_ev, "start ", NULL) == 0);   /* never exec'd */
    assert(close(ready[0]) == 0 && close(ready[1]) == 0);
    assert(close(go[0]) == 0 && close(go[1]) == 0);
    ctx_close(&c);
}

static int g_after_ready_w = -1;
static int g_after_go_r = -1;

/* after_check_getppid: read the parent, then let the test kill it before
 * returning the (now stale) value: the supervisor dies AFTER the check. */
static pid_t after_check_getppid(void)
{
    pid_t parent = getppid();
    char b = 'r';

    if (write(g_after_ready_w, &b, 1) != 1 ||
        read(g_after_go_r, &b, 1) != 1) {
        _exit(72);
    }
    return parent;
}

/* test_parent_death_after_check: the supervisor dies just AFTER the
 * child's getppid check, so the check passes. The parent-death SIGTERM
 * is then pending (blocked); the child must reset its handlers before
 * unblocking, so the SIGTERM ends it before execv. */
static void test_parent_death_after_check(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    int ready[2];
    int go[2];
    supervisor_sys sys = supervisor_real_sys;
    pid_t p;
    pid_t orphan;
    int status;
    char b;

    ctx_open(&c);
    fast_timing(&t);
    assert(pipe(ready) == 0 && pipe(go) == 0);
    g_after_ready_w = ready[1];
    g_after_go_r = go[0];
    sys.getppid = after_check_getppid;
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &sys, c.log);
    assert(read(ready[0], &b, 1) == 1);   /* the check has been made */
    assert(kill(p, SIGKILL) == 0);
    assert(wait_pid(p, &status, WAIT_MS));
    assert(write(go[1], &b, 1) == 1);

    orphan = wait_any(&status, WAIT_MS);
    if (orphan == 0) {
        (void)pkill_fake(&c);
    }
    assert(orphan > 0);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
    assert(count_lines(a_ev, "start ", NULL) == 0);   /* never exec'd */
    assert(close(ready[0]) == 0 && close(ready[1]) == 0);
    assert(close(go[0]) == 0 && close(go[1]) == 0);
    ctx_close(&c);
}

#endif

/* set_fake_path: test-fake-child next to this test binary. */
static void set_fake_path(const char *argv0)
{
    const char *slash = strrchr(argv0, '/');
    int n;

    if (slash == NULL) {
        n = snprintf(g_fake, sizeof g_fake, "./test-fake-child");
    } else {
        n = snprintf(g_fake, sizeof g_fake, "%.*s/test-fake-child",
                     (int)(slash - argv0), argv0);
    }
    assert(n > 0 && (size_t)n < sizeof g_fake);
    assert(access(g_fake, X_OK) == 0);
    n = snprintf(g_capture_sim, sizeof g_capture_sim, "%.*s/test-capture-sim",
                 (int)(strlen(g_fake) - strlen("/test-fake-child")), g_fake);
    assert(n > 0 && (size_t)n < sizeof g_capture_sim);
    assert(access(g_capture_sim, X_OK) == 0);
}

/* proc_fds: open descriptors of process pid (from /proc), or -1. */
static int proc_fds(pid_t pid)
{
    char path[64];
    DIR *d;
    struct dirent *e;
    int n = 0;

    (void)snprintf(path, sizeof path, "/proc/%ld/fd", (long)pid);
    d = opendir(path);
    if (d == NULL) {
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        n += e->d_name[0] != '.';
    }
    assert(closedir(d) == 0);
    return n - 1;   /* without opendir's own descriptor */
}

/* line_ns: mono_ns of the k-th line matching a and b. */
static uint64_t line_ns(const char *path, const char *a, const char *b,
                        int k)
{
    char line[1024];

    assert(nth_line(path, a, b, k, line, sizeof line));
    return field(line, " mono_ns=");
}

/* test_hb_healthy: steady heartbeats (and one message split across two
 * writes) keep both children running well past several deadlines; a
 * plain child next to them is never checked. */
static void test_hb_healthy(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    char d_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:hb=light", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "light",
                         "ok,s100,loop",
                         "--", "b:hb=hub", g_fake, (char *)ev(&c, "b", b_ev),
                         "beat", "hub", "half,s60,rest,s60,loop",
                         "--", "d", g_fake, (char *)ev(&c, "d", d_ev), "run",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=heartbeat_first * name=a ", "state=OK",
                      1, WAIT_MS));
    assert(wait_lines(c.log, "event=heartbeat_first * name=b ", "state=OK",
                      1, WAIT_MS));
    sleep_ms(1600);   /* four 400 ms deadlines */
    assert(count_lines(c.log, "event=child_hung", NULL) == 0);
    assert(count_lines(c.log, "event=heartbeat_malformed", NULL) == 0);
    assert(count_lines(c.log, "event=heartbeat_partial", NULL) == 0);
    assert(count_lines(c.log, "event=supervisor_start",
                       "hang_detection=heartbeat heartbeat_children=2") == 1);
    assert(count_lines(c.log, "event=child_start * name=a ",
                       "heartbeat=light first_heartbeat_due_ns=600000000 "
                       "due_mono_ns=")
           == 1);
    assert(count_lines(c.log, "event=child_start * name=d ", "heartbeat=")
           == 0);
    assert(count_lines(c.log, "event=heartbeat ", "hangs=0") >= 1);
    assert(count_lines(a_ev, "start ", NULL) == 1);
    assert(count_lines(b_ev, "start ", NULL) == 1);
    assert(count_lines(d_ev, "start ", NULL) == 1);
    expect_clean_exit(&c, stop_sup(p));
    ctx_close(&c);
}

/* test_hb_silent: one heartbeat, then silence. The child is hung once
 * the 400 ms gap deadline passes (not before), is stopped with SIGTERM,
 * ends as "hung" and is restarted. The supervisor's own descriptor count
 * is the same in run 1 and run 3, each measured in the same steady state
 * (just after the run's first heartbeat, with 400 ms of silence ahead).
 * The periodic heartbeat is 5 s, so only the deadline wakes the loop. */
static void test_hb_silent(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char line[1024];
    uint64_t first_ns;
    uint64_t due_ns;
    uint64_t hung_ns;
    int fds_one;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:hb=soil", g_fake, (char *)ev(&c, "a", a_ev),
                         "beat", "soil", "ok", NULL};
        make_opts(&c, words, &o);
    }
    t.heartbeat_ns = 5000 * MS;
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=heartbeat_first * name=a ", NULL, 1,
                      WAIT_MS));
    fds_one = proc_fds(p);
    assert(fds_one > 0);
    assert(wait_lines(c.log, "event=heartbeat_first * name=a ", NULL, 3,
                      WAIT_MS));
    assert(proc_fds(p) == fds_one);
    assert(wait_lines(c.log, "event=child_exit * name=a ", "end=hung", 3,
                      WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));

    /* The gap deadline is 400 ms after the loop's clock reading in which
     * the heartbeat was read, just before heartbeat_first is written. */
    assert(nth_line(c.log, "event=heartbeat_first * name=a ", NULL, 1, line,
                    sizeof line));
    first_ns = field(line, " mono_ns=");
    due_ns = field(line, " next_due_mono_ns=");
    assert(due_ns <= first_ns + 400 * MS);
    assert(due_ns + 50 * MS >= first_ns + 400 * MS);
    hung_ns = line_ns(c.log, "event=child_hung * name=a ", NULL, 1);
    assert(hung_ns >= due_ns);
    assert(hung_ns <= due_ns + 300 * MS);
    assert(nth_line(c.log, "event=child_hung * name=a ", NULL, 1, line,
                    sizeof line));
    assert(strstr(line, " first_heartbeat_seen=1 valid=1 malformed=0 "
                        "partial=0 pipe_open=1 deadline_ns=400000000")
           != NULL);
    assert(count_lines(c.log, "event=child_term * name=a ", "reason=hung")
           >= 3);
    assert(count_lines(c.log, "event=child_exit * name=a ",
                       "exit_status=0 * end=hung stop_requested=0") >= 3);
    assert(count_lines(c.log, "event=child_kill", NULL) == 0);
    assert(count_lines(a_ev, "term ", NULL) >= 3);
    assert(count_lines(c.log, "event=restart_scheduled * name=a ", NULL)
           >= 3);
    ctx_close(&c);
}

/* test_hb_never: no heartbeat at all is hung at the 600 ms first-
 * heartbeat deadline, measured from the start. The periodic heartbeat is
 * 5 s, so only the deadline wakes the loop in time. */
static void test_hb_never(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char line[1024];
    uint64_t start_ns;
    uint64_t due_ns;
    uint64_t hung_ns;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:hb=hub", g_fake, (char *)ev(&c, "a", a_ev),
                         "beat", "hub", "s1", NULL};
        make_opts(&c, words, &o);
    }
    t.heartbeat_ns = 5000 * MS;
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_hung * name=a ", NULL, 1,
                      WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    /* The deadline is 600 ms after a clock reading taken just before
     * the child_start line is written, and the hang is found at or after
     * it, within scheduling slack. */
    assert(nth_line(c.log, "event=child_start * name=a ", NULL, 1, line,
                    sizeof line));
    start_ns = field(line, " mono_ns=");
    due_ns = field(line, " due_mono_ns=");
    assert(due_ns <= start_ns + 600 * MS);
    assert(due_ns + 50 * MS >= start_ns + 600 * MS);
    hung_ns = line_ns(c.log, "event=child_hung * name=a ", NULL, 1);
    assert(hung_ns >= due_ns);
    assert(hung_ns <= due_ns + 300 * MS);
    assert(nth_line(c.log, "event=child_hung * name=a ", NULL, 1, line,
                    sizeof line));
    assert(strstr(line, " first_heartbeat_seen=0 valid=0 ") != NULL);
    assert(strstr(line, " deadline_ns=600000000") != NULL);
    assert(count_lines(c.log, "event=heartbeat_first", NULL) == 0);
    ctx_close(&c);
}

/* test_hb_kill: a hung child that ignores SIGTERM gets SIGKILL after its
 * group's stop timeout (300 ms here), and still ends as "hung". The
 * timeout runs from the detection time the hung line logs
 * (detected_mono_ns); the line's own mono_ns is read later, when it is
 * written, which under Valgrind can be well after detection. */
static void test_hb_kill(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    uint64_t hung_ns;
    uint64_t detected_ns;
    uint64_t kill_due_ns;
    uint64_t kill_ns;
    char line[1024];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:last:hb=hub", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "hub", "nosig,ok",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_exit * name=a ",
                      "signal=9 * end=hung", 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    hung_ns = line_ns(c.log, "event=child_hung * name=a ", NULL, 1);
    assert(nth_line(c.log, "event=child_hung * name=a ", NULL, 1, line,
                    sizeof line));
    detected_ns = field(line, " detected_mono_ns=");
    kill_due_ns = field(line, " kill_due_mono_ns=");
    assert(detected_ns <= hung_ns);
    assert(kill_due_ns == detected_ns + 300 * MS);
    kill_ns = line_ns(c.log, "event=child_kill * name=a ", "reason=hung", 1);
    assert(kill_ns >= kill_due_ns);
    assert(kill_ns <= kill_due_ns + 300 * MS);
    assert(count_lines(a_ev, "term ", NULL) == 0);
    ctx_close(&c);
}

/* flood_read: a heartbeat pipe that never runs dry: every read returns
 * 256 bytes that fail the magic check, whatever the child writes. Runs in
 * P; if this test has died (a failed assertion, for example if the read
 * cap regressed and P's loop starved, so its parent-death SIGTERM is
 * never acted on), P exits instead of spinning on. */
static ssize_t flood_read(int fd, void *buf, size_t len)
{
    (void)fd;
    if (getppid() != g_test_pid) {
        _exit(99);
    }
    memset(buf, 'X', len);
    return (ssize_t)len;
}

/*
 * test_hb_read_flood: a heartbeat pipe that never runs dry (flood_read)
 * must not starve the loop. Before the per-pass read cap, the supervisor
 * read until EAGAIN, so a child (or a descendant) writing faster than it
 * reads kept it from its deadline, stop and reap checks: on the desktop,
 * a supervisor slowed by Valgrind ignored SIGTERM for over 60 s under a
 * fake child's malformed flood. Here, deterministically:
 * - the child is still found hung at its deadline;
 * - exactly 10 heartbeat_malformed lines, then only counted: the
 *   periodic heartbeat line and the child_exit line carry the counts;
 * - draining the pipe after the child ended is capped and logged;
 * - a stop request still ends the supervisor cleanly.
 */
static void test_hb_read_flood(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    supervisor_sys sys = supervisor_real_sys;
    char a_ev[PATH_CAP];
    char line[1024];
    char nth_exit[1024];
    uint64_t start_ns;
    uint64_t due_ns;
    uint64_t hung_ns;
    int beats;
    pid_t p;

    sys.read = flood_read;
    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:hb=light:once", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "light",
                         "s60000", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &sys, c.log);
    assert(wait_lines(c.log, "event=child_exit * name=a ", "end=hung", 1,
                      WAIT_MS));
    assert(nth_line(c.log, "event=child_start * name=a ", NULL, 1, line,
                    sizeof line));
    start_ns = field(line, " mono_ns=");
    due_ns = field(line, " due_mono_ns=");
    assert(due_ns <= start_ns + 600 * MS);
    hung_ns = line_ns(c.log, "event=child_hung * name=a ", NULL, 1);
    assert(hung_ns >= due_ns);
    assert(hung_ns <= due_ns + 300 * MS);
    assert(count_lines(c.log, "event=heartbeat_malformed * name=a ", NULL)
           == 10);
    assert(count_lines(c.log, "event=heartbeat_drain_capped * name=a ",
                       "reads=1024 ") == 1);
    assert(nth_line(c.log, "event=child_exit * name=a ", NULL, 1, nth_exit,
                    sizeof nth_exit));
    assert(field(nth_exit, " hb_malformed=") > 10);
    assert(field(nth_exit, " hb_valid=") == 0);
    assert(field(nth_exit, " hb_partial=") == 0);
    /* a periodic line written after the run ended carries the total */
    beats = count_lines(c.log, "event=heartbeat ", "hb_malformed=");
    assert(wait_lines(c.log, "event=heartbeat ", "hb_malformed=", beats + 1,
                      WAIT_MS));
    assert(nth_line(c.log, "event=heartbeat ", "hb_malformed=", beats + 1,
                    line, sizeof line));
    assert(field(line, " hb_malformed=") ==
           field(nth_exit, " hb_malformed="));   /* the only run */
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_start * name=a ", NULL) == 1);
    ctx_close(&c);
}

/* test_hb_malformed: messages that never pass the checks (another
 * process's number, then a bad magic) are logged with their reason, at
 * most 10 per run, never reset the deadline, so the child is hung. */
static void test_hb_malformed(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char b_ev[PATH_CAP];
    char line[1024];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:once:hb=light", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "light",
                         "wrong,s20,loop",
                         "--", "b:hb=soil", g_fake, (char *)ev(&c, "b", b_ev),
                         "beat", "soil", "magic,s100,loop", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_exit * name=a ", "end=hung", 1,
                      WAIT_MS));
    assert(wait_lines(c.log, "event=child_exit * name=b ", "end=hung", 1,
                      WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    /* a runs once (":once"): exactly 10 lines, the 10th says so, and the
     * rest are only counted (about 30 messages arrive before the
     * deadline). */
    assert(count_lines(c.log, "event=heartbeat_malformed * name=a ",
                       "reason=wrong_process") == 10);
    assert(nth_line(c.log, "event=heartbeat_malformed * name=a ", NULL, 10,
                    line, sizeof line));
    assert(strstr(line, " count=10 note=") != NULL);
    assert(nth_line(c.log, "event=child_hung * name=a ", NULL, 1, line,
                    sizeof line));
    assert(strstr(line, " first_heartbeat_seen=0 valid=0 ") != NULL);
    assert(field(line, " malformed=") > 10);
    assert(count_lines(c.log, "event=heartbeat_malformed * name=b ",
                       "reason=bad_magic") >= 1);
    assert(count_lines(c.log, "event=heartbeat_first", NULL) == 0);
    ctx_close(&c);
}

/* test_hb_partial_exit: a valid heartbeat, 7 bytes of another, then exit
 * 1. The partial message is discarded and logged, and the run ends as an
 * ordinary failure, not a hang. */
static void test_hb_partial_exit(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:once:hb=light", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "light",
                         "ok,part7,exit1", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_not_restarted * name=a ",
                      "end=failed reason=once", 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=heartbeat_partial * name=a ",
                       "bytes=7") == 1);
    assert(count_lines(c.log, "event=heartbeat_first * name=a ", NULL) == 1);
    assert(count_lines(c.log, "event=child_hung", NULL) == 0);
    assert(count_lines(c.log, "event=heartbeat_pipe_closed", NULL) == 0);
    ctx_close(&c);
}

/* test_hb_closed: a child that closes its heartbeat fd but keeps running
 * is found hung at its deadline, with pipe_open=0. */
static void test_hb_closed(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    uint64_t first_ns;
    uint64_t hung_ns;
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:once:hb=hub", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "hub", "ok,close",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_not_restarted * name=a ",
                      "end=hung reason=once", 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_hung * name=a ",
                       "first_heartbeat_seen=1 valid=1 * pipe_open=0 "
                       "deadline_ns=400000000") == 1);
    first_ns = line_ns(c.log, "event=heartbeat_first * name=a ", NULL, 1);
    hung_ns = line_ns(c.log, "event=child_hung * name=a ", NULL, 1);
    assert(hung_ns >= first_ns + 300 * MS);
    assert(count_lines(a_ev, "start ", NULL) == 1);
    ctx_close(&c);
}

/* test_hb_degraded_state: DEGRADED heartbeats are logged when the state
 * changes and never cause a restart. */
static void test_hb_degraded_state(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    {
        char *words[] = {"--", "a:hb=soil", g_fake, (char *)ev(&c, "a", a_ev),
                         "beat", "soil", "ok,s100,deg,s100,deg,s100,loop",
                         NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_state * name=a ",
                      "state=DEGRADED previous=OK", 2, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_state * name=a ",
                       "state=OK previous=DEGRADED") >= 1);
    assert(count_lines(c.log, "event=child_hung", NULL) == 0);
    assert(count_lines(a_ev, "start ", NULL) == 1);
    ctx_close(&c);
}

/* test_hb_child_environment: a ":hb" child has exactly fds 0-3, fd 3 is
 * the write end of a non-blocking pipe without close-on-exec, and its
 * arguments end with "--heartbeat-fd 3". */
static void test_hb_child_environment(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char a_log[PATH_CAP];
    char text[4096];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    t.hb_first_ns = 5000 * MS;   /* "report" sends no heartbeat */
    path_in(a_log, c.run_dir, "a.log");
    {
        char *words[] = {"--", "a:hb=light", g_fake, (char *)ev(&c, "a", a_ev),
                         "report", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(a_log, "stderr line from", NULL, 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    read_file(a_log, text, sizeof text);
    assert(strstr(text, "fds 0 1 2 3\n") != NULL);
    assert(strstr(text, "\nfd3 wronly=1 nonblock=1 cloexec=0\n") != NULL);
    assert(strstr(text, "\nlast_args=--heartbeat-fd 3\n") != NULL);
    assert(count_lines(c.log, "event=child_hung", NULL) == 0);
    ctx_close(&c);
}

/* test_degraded: three failed runs in a row log child_degraded once; a
 * run of reset_after_ns logs child_recovered; three more failures log it
 * again. The child is retried throughout. The periodic heartbeat is 2 s,
 * so the recovery must be logged without relying on it: the 1.3 s run
 * ends before any periodic wakeup could notice it. */
static void test_degraded(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char counter[PATH_CAP];
    char line[1024];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    path_in(counter, c.dir, "counter");
    {
        /* Starts 1-3 exit 1 at once; start 4 runs 1300 ms (> 1000 ms). */
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "counter", counter, "1300", NULL};
        make_opts(&c, words, &o);
    }
    t.heartbeat_ns = 2000 * MS;
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_degraded * name=a ", NULL, 2,
                      WAIT_MS));
    assert(wait_lines(c.log, "event=heartbeat ", "degraded=1", 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(nth_line(c.log, "event=child_degraded * name=a ", NULL, 1, line,
                    sizeof line));
    assert(strstr(line, " failures=3 last_end=failed ") != NULL);
    assert(count_lines(c.log, "event=child_recovered * name=a ", NULL) == 1);
    /* Logged by the wakeup at 1000 ms, while the 1300 ms run lasts; the
     * end-of-run path is only a fallback for a missed wakeup. */
    assert(count_lines(c.log, "event=child_recovered * name=a ",
                       "logged at the end of the run") == 0);
    assert(line_ns(c.log, "event=child_recovered", NULL, 1) >
           line_ns(c.log, "event=child_degraded", NULL, 1));
    assert(line_ns(c.log, "event=child_degraded", NULL, 2) >
           line_ns(c.log, "event=child_recovered", NULL, 1));
    assert(nth_line(c.log, "event=child_degraded * name=a ", NULL, 2, line,
                    sizeof line));
    assert(strstr(line, " failures=3 ") != NULL);
    assert(count_lines(c.log, "event=child_gave_up", NULL) == 0);
    assert(unlink(counter) == 0);
    ctx_close(&c);
}

/* test_hb_stop_while_hung: a stop request while a hung child is being
 * stopped ends it as "stopped", not "hung", and nothing restarts. */
static void test_hb_stop_while_hung(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    t.stop_first_ns = 2000 * MS;   /* a long SIGTERM-to-SIGKILL window */
    {
        char *words[] = {"--", "a:hb=light", g_fake,
                         (char *)ev(&c, "a", a_ev), "beat", "light",
                         "nosig,ok", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_hung * name=a ", NULL, 1,
                      WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_exit * name=a ",
                       "end=killed_after_timeout") == 1);
    assert(count_lines(c.log, "event=child_exit * name=a ", "end=hung")
           == 0);
    assert(count_lines(c.log, "event=restart_scheduled", NULL) == 0);
    ctx_close(&c);
}

/*
 * test_hb_capture_sim: the real plant-capture main (test-capture-sim:
 * src/capture_main.c with a fake I2C device whose every transfer fails;
 * see tests/capture_sim_env.c) as a ":hb=soil" child of the supervisor.
 * - It gets "--heartbeat-fd 3", sends a valid first heartbeat (startup,
 *   STARTING, sent as OK), then DEGRADED once its reads fail, and is not
 *   hung or restarted while it keeps sending them.
 * - Stopped with SIGSTOP (alive but stuck), it is found hung, SIGKILLed
 *   (a stopped process cannot act on SIGTERM), ends as "hung" and is
 *   started again, and the new run sends heartbeats too.
 * - Its own log is labelled SIMULATED throughout.
 * The hub socket does not exist: readings are logged and dropped.
 */
static void test_hb_capture_sim(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char sock[PATH_CAP];
    char soil_log[PATH_CAP];
    char text[1 << 16];
    pid_t p;
    pid_t first;

    ctx_open(&c);
    fast_timing(&t);
    path_in(sock, c.dir, "no-hub.sock");
    path_in(soil_log, c.run_dir, "soil.log");
    {
        char *words[] = {"--", "soil:hb=soil", g_capture_sim,
                         "--sensor", "soil", "--bus", "1",
                         "--hub-socket", sock, "--tick-ms", "100",
                         "--every", "1", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=heartbeat_first * name=soil ",
                      "state=OK", 1, WAIT_MS));
    assert(wait_lines(c.log, "event=child_state * name=soil ",
                      "state=DEGRADED previous=OK", 1, WAIT_MS));
    sleep_ms(1200);   /* three 400 ms deadlines, still DEGRADED */
    assert(count_lines(c.log, "event=child_hung", NULL) == 0);
    assert(count_lines(c.log, "event=child_start * name=soil ", NULL) == 1);
    assert(count_lines(c.log, "event=heartbeat_malformed", NULL) == 0);

    first = child_pid(&c, "soil");
    assert(kill(first, SIGSTOP) == 0);
    assert(wait_lines(c.log, "event=child_exit * name=soil ",
                      "signal=9 * end=hung", 1, WAIT_MS));
    assert(count_lines(c.log, "event=child_kill * name=soil ", "reason=hung")
           == 1);
    assert(wait_lines(c.log, "event=heartbeat_first * name=soil ",
                      "state=OK", 2, WAIT_MS));
    assert(count_lines(c.log, "event=child_start * name=soil ", NULL) == 2);
    expect_clean_exit(&c, stop_sup(p));

    read_file(soil_log, text, sizeof text);
    assert(strstr(text, "SIMULATED sensor=soil event=heartbeat ") != NULL);
    assert(strstr(text, "LIVE") == NULL);
    assert(strstr(text, "event=heartbeat_pipe_failed") == NULL);
    assert(count_lines(c.log, "event=child_exit * name=soil ",
                       "end=stopped") == 1);
    ctx_close(&c);
}

/*
 * run_capture_sim: run test-capture-sim (the real plant-capture main with
 * a fake, failing I2C device; SIMULATED) for the soil sensor with
 * --heartbeat-fd 9, where fd 9 in the child is hb_fd (or closed if
 * hb_fd < 0). Its stdout goes to out_path. Returns the wait status.
 */
static int run_capture_sim(const ctx *c, int hb_fd, const char *out_path)
{
    char sock[PATH_CAP];
    int status;
    pid_t pid;

    path_in(sock, c->dir, "no-hub.sock");
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                       0600);
        char *argv[] = {g_capture_sim, "--sensor", "soil", "--bus", "1",
                        "--hub-socket", sock, "--tick-ms", "100",
                        "--every", "1", "--heartbeat-fd", "9", NULL};

        if (out < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            dup2(out, STDERR_FILENO) < 0) {
            _exit(90);
        }
        if (hb_fd >= 0 ? dup2(hb_fd, 9) != 9
                       : (close(9) != 0 && errno != EBADF)) {
            _exit(91);
        }
        execv(g_capture_sim, argv);
        _exit(92);
    }
    assert(wait_pid(pid, &status, WAIT_MS));
    return status;
}

/*
 * test_capture_hb_exit_codes: plant-capture's exit status for heartbeat
 * descriptors (Michael's review of #33). An invalid --heartbeat-fd is a
 * configuration error, exit 2, before any sink opens: a closed fd, and
 * the read end of a pipe. A heartbeat pipe that fails while running (the
 * read end closed: EPIPE) is a runtime error, exit 1, logged as
 * heartbeat_pipe_failed with the heartbeat's mono_ns.
 */
static void test_capture_hb_exit_codes(void)
{
    ctx c;
    char out[PATH_CAP];
    char text[1 << 14];
    const char *line;
    int p[2];
    int status;

    ctx_open(&c);
    path_in(out, c.dir, "capture.out");

    status = run_capture_sim(&c, -1, out);              /* not open */
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 2);
    read_file(out, text, sizeof text);
    assert(strstr(text, "--heartbeat-fd 9 is not usable: Bad file "
                        "descriptor") != NULL);
    assert(strstr(text, "event=heartbeat ") == NULL);   /* never ran */

    assert(pipe(p) == 0);
    status = run_capture_sim(&c, p[0], out);            /* read-only */
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 2);
    read_file(out, text, sizeof text);
    assert(strstr(text, "--heartbeat-fd 9 is not usable: not open for "
                        "writing") != NULL);
    assert(strstr(text, "event=heartbeat ") == NULL);

    assert(close(p[0]) == 0);                           /* reader gone */
    status = run_capture_sim(&c, p[1], out);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    assert(close(p[1]) == 0);
    read_file(out, text, sizeof text);
    line = strstr(text, "SIMULATED sensor=soil event=heartbeat_pipe_failed "
                        "tick=");
    assert(line != NULL);
    line = strstr(line, " mono_ns=");
    assert(line != NULL && line[9] >= '1' && line[9] <= '9');
    assert(strstr(text, " errno=32 ") != NULL);         /* EPIPE */
    assert(strstr(text, "LIVE") == NULL);
    ctx_close(&c);
}

/* test_degraded_gave_up: a degraded child that then exits 2 (a
 * configuration error) gives up and is no longer counted as degraded in
 * the heartbeat line; it is counted as given up. */
static void test_degraded_gave_up(void)
{
    ctx c;
    supervisor_options o;
    supervisor_timing t;
    char a_ev[PATH_CAP];
    char counter[PATH_CAP];
    pid_t p;

    ctx_open(&c);
    fast_timing(&t);
    path_in(counter, c.dir, "counter");
    {
        char *words[] = {"--", "a", g_fake, (char *)ev(&c, "a", a_ev),
                         "countexit", counter, "3", "2", NULL};
        make_opts(&c, words, &o);
    }
    p = start_sup(&c, &o, &t, &supervisor_real_sys, c.log);
    assert(wait_lines(c.log, "event=child_gave_up * name=a ", NULL, 1,
                      WAIT_MS));
    assert(wait_lines(c.log, "event=heartbeat ", "gave_up=1", 1, WAIT_MS));
    expect_clean_exit(&c, stop_sup(p));
    assert(count_lines(c.log, "event=child_degraded * name=a ",
                       "failures=3") == 1);
    assert(count_lines(c.log, "event=heartbeat ", "gave_up=1 * degraded=1")
           == 0);
    assert(count_lines(c.log, "event=heartbeat ", "gave_up=1 * degraded=0")
           >= 1);
    assert(unlink(counter) == 0);
    ctx_close(&c);
}

/* main: run every process test; no child may be left behind. */
int main(int argc, char **argv)
{
    int status;
    int fds_before;

    (void)argc;
    /* Line-buffered, so a forked child never repeats buffered output. */
    assert(setvbuf(stdout, NULL, _IOLBF, 0) == 0);
    g_test_pid = getpid();
    set_fake_path(argv[0]);
    {
        const char *tmp = getenv("TMPDIR");
        int n = snprintf(g_registry, sizeof g_registry,
                         "%s/sup-reg.XXXXXX/fake-children",
                         tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");

        assert(n > 0 && (size_t)n < sizeof g_registry);
        *strrchr(g_registry, '/') = '\0';
        assert(mkdtemp(g_registry) != NULL);
        g_registry[strlen(g_registry)] = '/';
        assert(setenv("FAKE_CHILD_REGISTRY", g_registry, 1) == 0);
    }
#ifdef __linux__
    assert(prctl(PR_SET_CHILD_SUBREAPER, 1UL, 0UL, 0UL, 0UL) == 0);
#endif
    fds_before = count_fds();

    test_child_guard();
    test_stray_filter();
    test_crash_restart();
    test_failure_bounded();
    test_backoff_reset();
    test_config_errors();
    test_start_retry();
    test_unexpected_exit_zero();
    test_stop_order();
    test_stop_timeout();
    test_term_blocked_at_start();
    test_closed_output_pipe();
    test_restart_after_program_missing();
    test_once();
    test_wakeups_on_time();
    test_fatal_error();
    test_sighup_stop();
    test_sighup_inherited_ignore();
    test_hub_listed_first();
    test_terminal_interrupt();
#ifdef __linux__
    test_group_sigterm();
#endif
    test_child_environment();
    test_lock_busy();
    test_state_marker();
    test_log_failure();
    test_hb_healthy();
    test_hb_silent();
    test_hb_never();
    test_hb_kill();
    test_hb_malformed();
    test_hb_read_flood();
    test_hb_partial_exit();
    test_hb_closed();
    test_hb_degraded_state();
    test_hb_child_environment();
    test_hb_stop_while_hung();
    test_hb_capture_sim();
    test_capture_hb_exit_codes();
    test_degraded();
    test_degraded_gave_up();
#ifdef __linux__
    test_supervisor_killed();
    test_parent_death_race();
    test_parent_death_after_check();
#else
    puts("parent-death tests SKIPPED: no PR_SET_PDEATHSIG on this system");
#endif

    REAP_LSAN_STRAYS();
    assert(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
    assert(count_fds() == fds_before);
#if defined(__SANITIZE_ADDRESS__) && defined(__linux__)
    printf("ASan build: reaped %lu LeakSanitizer tracer stray(s) "
           "(see reap_lsan_strays)\n", g_lsan_strays);
#endif
    assert(unlink(g_registry) == 0);
    *strrchr(g_registry, '/') = '\0';
    assert(rmdir(g_registry) == 0);
    puts("supervisor process tests passed");
    return 0;
}
