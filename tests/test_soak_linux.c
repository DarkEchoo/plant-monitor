#define _POSIX_C_SOURCE 200809L

#include "soak/recorder.h"
#include "../src/soak/recorder_sys.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Linux tests of the soak recorder with the real syscall table: the real
 * /proc, the real clocks and the real SIGTERM wait. The sampled process is
 * /bin/sleep started with argv[0] "soaktest-hub", and the recorder is told
 * to look for the soaktest-* names, so running these tests during a real
 * soak neither sees nor disturbs the real plant-* processes. Its CPU,
 * memory and fd values are whatever the kernel reports; the test checks
 * only that they were read (not "none"), never their size.
 */

#define FD_SCAN_MAX 1024
#define OUT_CAP 65536
#define NS_PER_S UINT64_C(1000000000)
#define TEST_HUB "soaktest-hub"

static const soak_programs test_programs = {
    TEST_HUB, "soaktest-capture", "soaktest-supervisor"
};

static char out_text[OUT_CAP];

/* open_fds: how many fds this process has open. */
static int open_fds(void)
{
    int fd;
    int n = 0;

    for (fd = 0; fd < FD_SCAN_MAX; fd++) {
        if (fcntl(fd, F_GETFD) != -1) {
            n++;
        }
    }
    return n;
}

/* slurp: everything written to f so far. */
static const char *slurp(FILE *f)
{
    size_t n;

    assert(fflush(f) == 0);
    rewind(f);
    n = fread(out_text, 1, OUT_CAP - 1, f);
    assert(n < OUT_CAP - 1);
    out_text[n] = '\0';
    assert(fseek(f, 0, SEEK_END) == 0);
    return out_text;
}

/* base_cfg: real /proc, real clock ticks, the three normal roles. */
static void base_cfg(soak_config *cfg, uint64_t interval_ns)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->proc_root = "/proc";
    cfg->programs = test_programs;
    cfg->expect[SOAK_ROLE_HUB] = 1;
    cfg->expect[SOAK_ROLE_LIGHT] = 1;
    cfg->expect[SOAK_ROLE_SOIL] = 1;
    cfg->ticks_per_s = sysconf(_SC_CLK_TCK);
    assert(cfg->ticks_per_s > 0);
    cfg->interval_ns = interval_ns;
}

/* start_fake_hub: /bin/sleep running as TEST_HUB. */
static pid_t start_fake_hub(void)
{
    pid_t pid = fork();

    assert(pid >= 0);
    if (pid == 0) {
        execl("/bin/sleep", TEST_HUB, "30", (char *)NULL);
        _exit(127);
    }
    /* Wait until the exec has replaced the forked copy's cmdline. */
    for (;;) {
        char path[64];
        char buf[32] = { 0 };
        FILE *f;

        (void)snprintf(path, sizeof path, "/proc/%ld/cmdline", (long)pid);
        f = fopen(path, "r");
        assert(f != NULL);
        (void)fread(buf, 1, sizeof buf - 1, f);
        assert(fclose(f) == 0);
        if (strcmp(buf, TEST_HUB) == 0) {
            return pid;
        }
        {
            struct timespec ts = { 0, 10000000 };   /* 10 ms */

            (void)nanosleep(&ts, NULL);
        }
    }
}

/* test_real_process: a live process is found with real values; once it
 * is gone, it is reported missing. */
static void test_real_process(void)
{
    soak_config cfg;
    soak_recorder *r = calloc(1, sizeof *r);
    FILE *out = tmpfile();
    pid_t pid = start_fake_hub();
    char want[128];
    const char *line;
    int status;

    assert(r != NULL && out != NULL);
    base_cfg(&cfg, 60 * NS_PER_S);
    assert(soak_begin(r, &cfg, out, &soak_real_sys) == 0);
    assert(strstr(slurp(out), " hub_program=" TEST_HUB " ") != NULL);
    assert(soak_sample(r, 0) == 0);
    (void)snprintf(want, sizeof want, "role=hub pid=%ld start_ticks=",
                   (long)pid);
    line = strstr(slurp(out), want);
    assert(line != NULL);
    assert(strstr(out_text, " boot_id=none") == NULL);
    assert(strncmp(strstr(line, "state="), "state=S", 7) == 0);
    assert(strstr(line, "cpu_ms=none") == NULL);
    assert(strstr(line, "rss_kb=none") == NULL);
    assert(strstr(line, "hwm_kb=none") == NULL);
    assert(strstr(line, "fds=none") == NULL);

    assert(kill(pid, SIGKILL) == 0);
    assert(waitpid(pid, &status, 0) == pid);
    assert(soak_sample(r, 0) == 0);
    assert(strstr(slurp(out), "sample=2 role=hub missing_samples=1") !=
           NULL);
    assert(soak_end(r, SOAK_STOP_SAMPLES) == 0);
    assert(strstr(slurp(out), " boot_changed=0 ") != NULL);
    assert(fclose(out) == 0);
    free(r);
}

/*
 * run_child: fork with the stop signals already blocked (the child
 * inherits the mask, so a SIGTERM sent at any time after fork waits for
 * the recorder instead of killing the child), then restore the parent's
 * mask. The child optionally sends itself SIGTERM first (so it is pending
 * before any wait), runs the recorder and exits 0 only if soak_run
 * returned 0 and no fd was left open. Returns the child's pid.
 */
static pid_t run_child(FILE *out, uint64_t interval_ns, uint64_t samples,
                       int term_first)
{
    pid_t pid;
    sigset_t stops;
    sigset_t old;

    assert(fflush(out) == 0);
    assert(sigemptyset(&stops) == 0 && sigaddset(&stops, SIGTERM) == 0 &&
           sigaddset(&stops, SIGINT) == 0);
    assert(sigprocmask(SIG_BLOCK, &stops, &old) == 0);
    pid = fork();
    assert(pid >= 0);
    if (pid != 0) {
        assert(sigprocmask(SIG_SETMASK, &old, NULL) == 0);
    }
    if (pid == 0) {
        soak_config cfg;
        soak_recorder *r = calloc(1, sizeof *r);
        int fds;
        int rc;

        if (r == NULL || soak_block_stop_signals() != 0) {
            _exit(3);
        }
        if (term_first && raise(SIGTERM) != 0) {
            _exit(4);
        }
        base_cfg(&cfg, interval_ns);
        cfg.max_samples = samples;
        fds = open_fds();
        rc = soak_run(r, &cfg, out, &soak_real_sys);
        free(r);
        if (fflush(out) != 0) {
            _exit(5);
        }
        _exit(rc != 0 ? 1 : open_fds() != fds ? 2 : 0);
    }
    return pid;
}

/* elapsed_ns: CLOCK_MONOTONIC since start. */
static uint64_t elapsed_ns(const struct timespec *start)
{
    struct timespec now;

    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint64_t)(now.tv_sec - start->tv_sec) * NS_PER_S +
           (uint64_t)now.tv_nsec - (uint64_t)start->tv_nsec;
}

/* test_sigterm_stops_cleanly: SIGTERM during a 60 s wait ends it at once
 * with a final sample, exit 0 and no fd left open. */
static void test_sigterm_stops_cleanly(void)
{
    FILE *out = tmpfile();
    struct timespec start;
    struct timespec pause = { 0, 300000000 };   /* 300 ms */
    pid_t pid;
    int status;

    assert(out != NULL);
    assert(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
    pid = run_child(out, 60 * NS_PER_S, 0, 0);
    (void)nanosleep(&pause, NULL);
    assert(kill(pid, SIGTERM) == 0);
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(elapsed_ns(&start) < 10 * NS_PER_S);
    slurp(out);
    assert(strstr(out_text, "event=start ") != NULL);
    assert(strstr(out_text, " sample=2 ") != NULL);
    assert(strstr(out_text, " final=1") != NULL);
    assert(strstr(out_text, "event=stop ") != NULL);
    assert(strstr(out_text, " reason=signal samples=2 ") != NULL);
    assert(fclose(out) == 0);
}

/* test_pending_sigterm: a SIGTERM sent before the first wait is not lost
 * (no handler race): the run stops right after its first sample. */
static void test_pending_sigterm(void)
{
    FILE *out = tmpfile();
    pid_t pid;
    int status;

    assert(out != NULL);
    pid = run_child(out, 60 * NS_PER_S, 0, 1);
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(strstr(slurp(out), " reason=signal samples=2 ") != NULL);
    assert(fclose(out) == 0);
}

/* test_real_interval: 3 samples 1 s apart take about 2 s. */
static void test_real_interval(void)
{
    FILE *out = tmpfile();
    struct timespec start;
    uint64_t took;
    pid_t pid;
    int status;

    assert(out != NULL);
    assert(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
    pid = run_child(out, NS_PER_S, 3, 0);
    assert(waitpid(pid, &status, 0) == pid);
    took = elapsed_ns(&start);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(took >= 2 * NS_PER_S && took < 6 * NS_PER_S);
    assert(strstr(slurp(out), " reason=samples samples=3 ") != NULL);
    assert(strstr(out_text, " final=1") == NULL);
    assert(fclose(out) == 0);
}

/* main: run every test and check no fd was left open. */
int main(void)
{
    int fds_before = open_fds();

    test_real_process();
    test_sigterm_stops_cleanly();
    test_pending_sigterm();
    test_real_interval();
    assert(open_fds() == fds_before);
    puts("soak recorder Linux tests passed (real /proc and signals; the "
         "sampled process is /bin/sleep named " TEST_HUB ")");
    return 0;
}
