#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "soak/recorder.h"
#include "soak/recorder_args.h"
#include "../src/soak/recorder_sys.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the soak recorder (soak/recorder.h, soak/recorder_args.h).
 * Each test builds a fake /proc tree in a fresh mkdtemp folder (cmdline,
 * stat, status and fd/ per process, plus the boot ID), so no real process
 * is sampled and every number is one the test wrote, not a measurement.
 * The syscall table calls the real file calls but can fail or interrupt
 * them on request; the clock and the wait are fake.
 */

#define PATH_CAP 512
#define OUT_CAP 65536
#define FD_SCAN_MAX 1024
#define NS_PER_S UINT64_C(1000000000)

static char temp_dir[PATH_CAP];
static char proc_dir[PATH_CAP];
static char out_text[OUT_CAP];

/* ---- a syscall table that fails on request ---- */

static struct {
    const char *fail_path;      /* open of a path ending so fails */
    int fail_open_errno;
    const char *pread_path;     /* pread of a path ending so fails */
    int pread_errno;
    int pread_eintr;            /* first n preads return EINTR */
    const char *close_path;     /* close of that file fails (EIO) */
    int opendir_errno;          /* opendir of the proc root fails */
    int readdir_errno;          /* readdir of the proc root fails */
    int clock_errno;            /* every clock_gettime fails */
    uint64_t mono_ns;
    uint64_t real_ns;
    /* wait_until: stop after wait_stop_after waits; error if set */
    unsigned waits;
    unsigned wait_stop_after;
    int wait_errno;
    uint64_t wait_jump_ns;      /* added to mono_ns on one wait */
    unsigned wait_jump_on;      /* 1-based wait number to jump on */
    uint64_t last_deadline_ns;
    int fd_path_fd;             /* the fd to fail at close */
    int pread_fd;
} fault;

/* ends_with: s ends with suffix. */
static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s);
    size_t b = strlen(suffix);

    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* f_open: fail on request, else the real open. */
static int f_open(const char *path)
{
    int fd;

    if (fault.fail_path != NULL && ends_with(path, fault.fail_path)) {
        errno = fault.fail_open_errno;
        return -1;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && fault.close_path != NULL &&
        ends_with(path, fault.close_path)) {
        fault.fd_path_fd = fd;
    }
    if (fd >= 0 && fault.pread_path != NULL &&
        ends_with(path, fault.pread_path)) {
        fault.pread_fd = fd;
    }
    return fd;
}

/* f_fstat: the real fstat. */
static int f_fstat(int fd, struct stat *st)
{
    return fstat(fd, st);
}

/* f_pread: EINTR or an error on request, else the real pread. */
static ssize_t f_pread(int fd, void *buf, size_t len, off_t off)
{
    if (fault.pread_eintr > 0) {
        fault.pread_eintr--;
        errno = EINTR;
        return -1;
    }
    if (fault.pread_errno != 0 && fd == fault.pread_fd) {
        errno = fault.pread_errno;
        return -1;
    }
    return pread(fd, buf, len, off);
}

/* f_close: closes for real, then reports EIO on request. */
static int f_close(int fd)
{
    int rc = close(fd);

    if (fd == fault.pread_fd) {
        fault.pread_fd = -1;     /* the number may be reused */
    }
    if (rc == 0 && fd == fault.fd_path_fd && fault.close_path != NULL) {
        fault.fd_path_fd = -1;
        errno = EIO;
        return -1;
    }
    return rc;
}

static DIR *root_dir_seen;   /* the proc root, for the readdir fault */

/* f_opendir: fail the proc root on request. */
static DIR *f_opendir(const char *path)
{
    if (fault.opendir_errno != 0 && strcmp(path, proc_dir) == 0) {
        errno = fault.opendir_errno;
        return NULL;
    }
    {
        DIR *d = opendir(path);

        if (d != NULL && strcmp(path, proc_dir) == 0) {
            root_dir_seen = d;
        }
        return d;
    }
}


/* f_readdir: fail after the first entry of the proc root on request. */
static struct dirent *f_readdir(DIR *dir)
{
    if (fault.readdir_errno != 0 && dir == root_dir_seen) {
        errno = fault.readdir_errno;
        return NULL;
    }
    return readdir(dir);
}

/* f_closedir: the real closedir. */
static int f_closedir(DIR *dir)
{
    return closedir(dir);
}

/* f_clock: the fake clocks, or a failure. */
static int f_clock(clockid_t clock, struct timespec *ts)
{
    uint64_t ns = clock == CLOCK_MONOTONIC ? fault.mono_ns : fault.real_ns;

    if (fault.clock_errno != 0) {
        errno = fault.clock_errno;
        return -1;
    }
    ts->tv_sec = (time_t)(ns / NS_PER_S);
    ts->tv_nsec = (long)(ns % NS_PER_S);
    return 0;
}

/* f_wait: moves the fake clock to the deadline (plus a jump on request);
 * stops after wait_stop_after waits. */
static int f_wait(uint64_t deadline_ns, int *stop)
{
    fault.waits++;
    fault.last_deadline_ns = deadline_ns;
    if (fault.wait_errno != 0) {
        return fault.wait_errno;
    }
    if (fault.wait_stop_after != 0 && fault.waits >= fault.wait_stop_after) {
        *stop = 1;
        fault.mono_ns += NS_PER_S;
        return 0;
    }
    *stop = 0;
    if (deadline_ns > fault.mono_ns) {
        fault.real_ns += deadline_ns - fault.mono_ns;
        fault.mono_ns = deadline_ns;
    }
    if (fault.wait_jump_on == fault.waits) {
        fault.mono_ns += fault.wait_jump_ns;
    }
    return 0;
}

/* f_getpid: a fixed pid so lines can be compared. */
static long f_getpid(void)
{
    return 999;
}

static const soak_sys fake_sys = {
    f_open, f_fstat, f_pread, f_close, f_opendir, f_readdir, f_closedir,
    f_clock, f_wait, f_getpid
};

/* ---- the fake /proc tree ---- */

/* path_of: temp_dir-relative path. */
static void path_of(char *out, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(out, PATH_CAP, fmt, ap);
    va_end(ap);
    assert(n > 0 && n < PATH_CAP);
}

/* write_file: replace a file's contents. */
static void write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");

    assert(f != NULL);
    assert(fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

/* append_file: add to a file. */
static void append_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "ab");

    assert(f != NULL);
    assert(fputs(text, f) >= 0);
    assert(fclose(f) == 0);
}

/* remove_tree: delete a folder and everything in it (two levels down is
 * all the fake tree uses, plus sys/kernel/random). */
static void remove_tree(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *e;
    char child[PATH_CAP];
    struct stat st;

    if (d == NULL) {
        return;
    }
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        path_of(child, "%s/%s", path, e->d_name);
        assert(lstat(child, &st) == 0);
        if (S_ISDIR(st.st_mode)) {
            remove_tree(child);
        } else {
            assert(unlink(child) == 0);
        }
    }
    assert(closedir(d) == 0);
    assert(rmdir(path) == 0);
}

/* make_dirs: mkdir -p for a path under temp_dir. */
static void make_dirs(const char *path)
{
    char buf[PATH_CAP];
    char *p;

    path_of(buf, "%s", path);
    for (p = buf + strlen(temp_dir) + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            assert(mkdir(buf, 0755) == 0 || errno == EEXIST);
            *p = '/';
        }
    }
    assert(mkdir(buf, 0755) == 0 || errno == EEXIST);
}

/* fake_proc: one process in the tree. cmd is NUL-separated (cmd_len
 * bytes); nfds entries in fd/. A NULL status writes none. */
static void fake_proc(long pid, const char *cmd, size_t cmd_len,
                      const char *comm, char state, unsigned utime,
                      unsigned stime, unsigned start, const char *status,
                      int nfds)
{
    char path[PATH_CAP];
    char stat_line[512];
    int i;

    path_of(path, "%s/%ld/fd", proc_dir, pid);
    make_dirs(path);
    path_of(path, "%s/%ld/cmdline", proc_dir, pid);
    write_file(path, cmd, cmd_len);
    (void)snprintf(stat_line, sizeof stat_line,
                   "%ld (%s) %c 1 %ld %ld 0 -1 4194560 300 0 0 0 %u %u 0 0 "
                   "20 0 1 0 %u 2797568 300 18446744073709551615 1 1 0 0 0 "
                   "0 0 0 0 0 0 0 17 2 0 0 0 0 0\n", pid, comm, state,
                   pid, pid, utime, stime, start);
    path_of(path, "%s/%ld/stat", proc_dir, pid);
    write_file(path, stat_line, strlen(stat_line));
    if (status != NULL) {
        path_of(path, "%s/%ld/status", proc_dir, pid);
        write_file(path, status, strlen(status));
    }
    for (i = 0; i < nfds; i++) {
        path_of(path, "%s/%ld/fd/%d", proc_dir, pid, i);
        write_file(path, "", 0);
    }
}

#define STATUS(rss, hwm) \
    "Name:\tx\nState:\tS (sleeping)\nVmHWM:\t" hwm " kB\nVmRSS:\t" rss \
    " kB\nThreads:\t1\n"

static const char hub_cmd[] = "/home/pi/pm/build/plant-hub\0--data-dir\0d";
static const char light_cmd[] =
    "build/plant-capture\0--sensor\0light\0--hub-socket\0s";
static const char soil_cmd[] =
    "build/plant-capture\0--sensor\0soil\0--hub-socket\0s";
static const char sup_cmd[] = "build/plant-supervisor";

/* fake_hub, fake_light, fake_soil: the three normal processes. */
static void fake_hub(long pid, unsigned utime, unsigned start)
{
    fake_proc(pid, hub_cmd, sizeof hub_cmd, "plant-hub", 'S', utime, 50,
              start, STATUS("1196", "1300"), 5);
}

static void fake_light(long pid, unsigned start)
{
    fake_proc(pid, light_cmd, sizeof light_cmd, "plant-capture", 'S', 30,
              10, start, STATUS("900", "950"), 4);
}

static void fake_soil(long pid, unsigned start)
{
    fake_proc(pid, soil_cmd, sizeof soil_cmd, "plant-capture", 'S', 20, 10,
              start, STATUS("880", "940"), 4);
}

/* remove_proc: the process exited. */
static void remove_proc(long pid)
{
    char path[PATH_CAP];

    path_of(path, "%s/%ld", proc_dir, pid);
    remove_tree(path);
}

/* set_boot_id: the fake boot ID file. */
static void set_boot_id(const char *id)
{
    char path[PATH_CAP];

    path_of(path, "%s/sys/kernel/random", proc_dir);
    make_dirs(path);
    path_of(path, "%s/sys/kernel/random/boot_id", proc_dir);
    write_file(path, id, strlen(id));
}

/* ---- the recorder under test ---- */

static FILE *out;
static char out_path[PATH_CAP];

/* setup: fresh temp folder, proc tree, output file and faults. */
static void setup(soak_config *cfg)
{
    char tmpl[] = "/tmp/test_soak_recorder.XXXXXX";

    assert(mkdtemp(tmpl) != NULL);
    path_of(temp_dir, "%s", tmpl);
    path_of(proc_dir, "%s/proc", temp_dir);
    assert(mkdir(proc_dir, 0755) == 0);
    set_boot_id("0f6c2f9e-6a7d-4a43-9d1b-6f1e0c7d0a11\n");
    memset(&fault, 0, sizeof fault);
    fault.fd_path_fd = -1;
    fault.pread_fd = -1;
    fault.mono_ns = 1000 * NS_PER_S;
    fault.real_ns = UINT64_C(1796256000) * NS_PER_S;
    root_dir_seen = NULL;
    path_of(out_path, "%s/recorder.log", temp_dir);
    out = fopen(out_path, "w");
    assert(out != NULL);
    memset(cfg, 0, sizeof *cfg);
    cfg->proc_root = proc_dir;
    cfg->expect[SOAK_ROLE_HUB] = 1;
    cfg->expect[SOAK_ROLE_LIGHT] = 1;
    cfg->expect[SOAK_ROLE_SOIL] = 1;
    cfg->ticks_per_s = 100;
    cfg->interval_ns = 60 * NS_PER_S;
}

/* read_out: the recorder's text so far, in out_text. */
static const char *read_out(void)
{
    FILE *f;
    size_t n;

    assert(fflush(out) == 0);
    f = fopen(out_path, "r");
    assert(f != NULL);
    n = fread(out_text, 1, OUT_CAP - 1, f);
    assert(n < OUT_CAP - 1);
    out_text[n] = '\0';
    assert(fclose(f) == 0);
    return out_text;
}

/* teardown: close and delete everything. */
static void teardown(void)
{
    if (out != NULL) {
        assert(fclose(out) == 0);
        out = NULL;
    }
    remove_tree(temp_dir);
}

/* has: the output contains s. */
static int has(const char *s)
{
    return strstr(read_out(), s) != NULL;
}

/* count_of: how many times s appears in the output. */
static int count_of(const char *s)
{
    const char *p = read_out();
    int n = 0;

    while ((p = strstr(p, s)) != NULL) {
        n++;
        p += strlen(s);
    }
    return n;
}

/* line_with: the first output line containing s (in a static buffer). */
static const char *line_with(const char *s)
{
    static char line[4096];
    const char *p = strstr(read_out(), s);
    const char *start;
    const char *end;

    assert(p != NULL);
    start = p;
    while (start > out_text && start[-1] != '\n') {
        start--;
    }
    end = strchr(p, '\n');
    assert(end != NULL && (size_t)(end - start) < sizeof line);
    memcpy(line, start, (size_t)(end - start));
    line[end - start] = '\0';
    return line;
}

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

/* ---- tests ---- */

/* test_all_present: one sample of three healthy processes, then a second
 * sample 60 s later with 0.6 s more hub CPU (1.00%). */
static void test_all_present(void)
{
    soak_config cfg;
    soak_recorder r;
    const char *l;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fake_light(102, 5001);
    fake_soil(103, 5002);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    l = line_with("event=start");
    {
        static const char prefix[] =
            "UNKNOWN proc=recorder event=start mono_ns=1000000000000 "
            "pid=999 boot_id=0f6c2f9e-6a7d-4a43-9d1b-6f1e0c7d0a11 "
            "realtime_ns=1796256000000000000 interval_ns=60000000000 ";

        assert(strncmp(l, prefix, strlen(prefix)) == 0);
    }
    assert(strstr(l, " expect=hub,light,soil ") != NULL);
    assert(strstr(l, " hub_log=none light_log=none soil_log=none") != NULL);
    l = line_with("event=sample");
    assert(strstr(l, " sample=1 ") != NULL);
    assert(strstr(l, " hub=present light=present soil=present "
                     "supervisor=not_expected matched=3 unclassified=0 "
                     "scan_errors=0") != NULL);
    l = line_with("event=proc mono_ns=1000000000000 sample=1 role=hub");
    assert(strstr(l, " pid=101 start_ticks=5000 state=S cpu_ms=3000 "
                     "cpu_pct_x100=none cpu_pct_reason=first_sample "
                     "rss_kb=1196 hwm_kb=1300 fds=5 restarts=0") != NULL);
    assert(has("role=light pid=102 start_ticks=5001 state=S cpu_ms=400 "));
    assert(has("role=soil pid=103 start_ticks=5002 state=S cpu_ms=300 "));
    assert(!has("event=missing"));

    fake_hub(101, 310, 5000);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    l = line_with("sample=2 role=hub");
    assert(strstr(l, " cpu_ms=3600 cpu_pct_x100=100 rss_kb=") != NULL);
    assert(soak_end(&r, SOAK_STOP_SAMPLES) == 0);
    l = line_with("event=stop");
    assert(strstr(l, " reason=samples samples=2 late_wakeups=0 "
                     "missed_samples=0 boot_id=0f6c2f9e-6a7d-4a43-9d1b-"
                     "6f1e0c7d0a11 boot_changed=0 realtime_ns=") != NULL);
    teardown();
}

/* test_missing_and_duplicate: soil gone, two hubs, supervisor expected. */
static void test_missing_and_duplicate(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    cfg.expect[SOAK_ROLE_SUPERVISOR] = 1;
    fake_hub(101, 250, 5000);
    fake_hub(201, 10, 7000);
    fake_light(102, 5001);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=duplicate light=present soil=missing "
               "supervisor=missing matched=3 "));
    assert(has("event=duplicate mono_ns=1000000000000 sample=1 role=hub "
               "count=2"));
    assert(has("role=hub pid=101 duplicate=1 start_ticks=5000 "));
    assert(has("role=hub pid=201 duplicate=1 start_ticks=7000 "));
    assert(has("cpu_pct_x100=none cpu_pct_reason=duplicate"));
    assert(has("event=missing mono_ns=1000000000000 sample=1 role=soil "
               "missing_samples=1"));
    assert(has("event=missing mono_ns=1000000000000 sample=1 "
               "role=supervisor missing_samples=1"));
    fake_proc(300, sup_cmd, sizeof sup_cmd, "plant-superviso", 'S', 1, 1,
              8000, STATUS("500", "500"), 6);
    assert(soak_sample(&r, 0) == 0);
    assert(has("role=soil missing_samples=2"));
    assert(has("sample=2 role=supervisor pid=300 "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_restart_and_pid_reuse: a new start time with the same PID is a
 * new process; so is a new PID; a gap while missing is counted. */
static void test_restart_and_pid_reuse(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fake_light(102, 5001);
    fake_soil(103, 5002);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    /* the PID is reused by a new hub */
    fake_hub(101, 2, 9000);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("event=restart mono_ns=1060000000000 sample=2 role=hub "
               "old_pid=101 old_start_ticks=5000 pid=101 start_ticks=9000 "
               "missing_samples=0 restarts=1"));
    assert(has("sample=2 role=hub pid=101 start_ticks=9000 state=S "
               "cpu_ms=520 cpu_pct_x100=none cpu_pct_reason=restarted "));
    /* gone for one sample, then back with a new PID */
    remove_proc(101);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=3 role=hub missing_samples=1"));
    fake_hub(150, 2, 9500);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=4 role=hub old_pid=101 old_start_ticks=9000 "
               "pid=150 start_ticks=9500 missing_samples=1 restarts=2"));
    assert(has("sample=4 role=hub pid=150 start_ticks=9500 state=S "
               "cpu_ms=520 cpu_pct_x100=none cpu_pct_reason=restarted "
               "rss_kb=1196 hwm_kb=1300 fds=5 restarts=2"));
    assert(count_of("event=restart") == 2);
    /* seen again, so the next absence counts from 1 again */
    remove_proc(150);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=5 role=hub missing_samples=1"));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_read_errors_are_not_zero: each unreadable value is logged as none
 * with its errno, never as 0. */
static void test_read_errors_are_not_zero(void)
{
    soak_config cfg;
    soak_recorder r;
    char path[PATH_CAP];

    setup(&cfg);
    /* a zombie-like status without VmRSS */
    fake_proc(101, hub_cmd, sizeof hub_cmd, "plant-hub", 'S', 1, 1, 5000,
              "Name:\tplant-hub\nVmHWM:\t 64 kB\n", 2);
    /* no stat file and no fd folder */
    fake_light(102, 5001);
    path_of(path, "%s/102/stat", proc_dir);
    assert(unlink(path) == 0);
    path_of(path, "%s/102/fd", proc_dir);
    remove_tree(path);
    /* status that fails to read */
    fake_soil(103, 5002);
    fault.pread_path = "/103/status";
    fault.pread_errno = EIO;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has("role=hub pid=101 start_ticks=5000 state=S cpu_ms=20 "
               "cpu_pct_x100=none cpu_pct_reason=first_sample "
               "rss_kb=none rss_errno=2 hwm_kb=64 fds=2 "));
    assert(has("role=light pid=102 start_ticks=none state=none "
               "cpu_ms=none stat_errno=2 cpu_pct_x100=none "
               "cpu_pct_reason=stat_failed rss_kb=900 hwm_kb=950 "
               "fds=none fds_errno=2 restarts=0"));
    assert(has("role=soil pid=103 start_ticks=5002 state=S cpu_ms=300 "
               "cpu_pct_x100=none cpu_pct_reason=first_sample "
               "rss_kb=none rss_errno=5 hwm_kb=none hwm_errno=5 fds=4 "));
    assert(!has("rss_kb=0 "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_cpu_edges: no time between samples and CPU time going down give
 * no percentage (never a division by zero or a wrapped value). */
static void test_cpu_edges(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(soak_sample(&r, 0) == 0);            /* same mono_ns */
    assert(has("sample=2 role=hub pid=101 start_ticks=5000 state=S "
               "cpu_ms=3000 cpu_pct_x100=none "
               "cpu_pct_reason=no_time_passed "));
    fake_hub(101, 100, 5000);                   /* same process, less CPU */
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=3 role=hub pid=101 start_ticks=5000 state=S "
               "cpu_ms=1500 cpu_pct_x100=none "
               "cpu_pct_reason=cpu_went_down "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_cmdline_error_is_unknown: when some cmdline could not be read, an
 * absent role may be that process: unknown, never missing. */
static void test_cmdline_error_is_unknown(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fake_light(102, 5001);
    fake_proc(7, soil_cmd, sizeof soil_cmd, "plant-capture", 'S', 1, 1,
              4000, STATUS("1", "1"), 1);
    fault.fail_path = "/7/cmdline";
    fault.fail_open_errno = EACCES;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=present light=present soil=unknown "
               "supervisor=unknown matched=2 unclassified=0 "
               "scan_errors=1\n"));
    assert(!has("event=missing"));
    fault.fail_path = NULL;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=2 role=soil pid=7 "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_eintr_and_close_errors: EINTR is retried; a failed close is an
 * error for that value. */
static void test_eintr_and_close_errors(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fault.pread_eintr = 3;
    fault.close_path = "/101/status";
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has("role=hub pid=101 start_ticks=5000 state=S cpu_ms=3000 "));
    assert(has("rss_kb=none rss_errno=5 hwm_kb=none hwm_errno=5 fds=5"));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_unclassified_leftover: a zombie of ours has an empty cmdline; it is
 * reported, not counted as any role. Kernel threads are ignored. */
static void test_unclassified_leftover(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fake_proc(66, "", 0, "plant-capture", 'Z', 3, 1, 4000, NULL, 0);
    fake_proc(2, "", 0, "kthreadd", 'S', 0, 0, 0, NULL, 0);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=present light=missing soil=missing "
               "supervisor=not_expected matched=1 unclassified=1 "));
    assert(has("event=unclassified mono_ns=1000000000000 sample=1 pid=66 "
               "comm=plant-capture state=Z"));
    assert(!has("comm=kthreadd"));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_zombie_and_stopped: one instance in Z or T state is not present. */
static void test_zombie_and_stopped(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_proc(101, hub_cmd, sizeof hub_cmd, "plant-hub", 'Z', 1, 1, 5000,
              "Name:\tplant-hub\n", 0);
    fake_proc(102, light_cmd, sizeof light_cmd, "plant-capture", 'T', 1, 1,
              5001, STATUS("1", "1"), 1);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=zombie light=stopped soil=missing "));
    assert(has("role=hub pid=101 start_ticks=5000 state=Z "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_scan_failure: a failed /proc scan is unknown, never missing. */
static void test_scan_failure(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fault.opendir_errno = EMFILE;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=unknown light=unknown soil=unknown "
               "supervisor=unknown matched=0 unclassified=0 scan_errors=1 "
               "scan_errno=24"));
    assert(!has("event=missing"));
    assert(!has("event=proc "));
    teardown();

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fault.readdir_errno = EIO;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has(" hub=unknown light=unknown soil=unknown "
               "supervisor=unknown matched=0 unclassified=0 scan_errors=1 "
               "scan_errno=5"));
    teardown();
}

/* test_logs: cumulative event counts, appends, truncation, missing logs,
 * counters and the data label. */
static void test_logs(void)
{
    soak_config cfg;
    soak_recorder r;
    char hub_log[PATH_CAP];
    char light_log[PATH_CAP];
    const char *l;
    static const char hub_first[] =
        "LIVE proc=hub event=store_open mono_ns=1 dir=d\n"
        "LIVE proc=hub event=accepted mono_ns=3\n"
        "LIVE proc=hub event=accepted mono_ns=4\nLIVE proc=hub ev";
    char want[256];

    setup(&cfg);
    path_of(hub_log, "%s/hub.log", temp_dir);
    path_of(light_log, "%s/light.log", temp_dir);
    write_file(hub_log, "", 0);
    append_file(hub_log, hub_first);
    cfg.log_path[SOAK_SOURCE_HUB] = hub_log;
    cfg.log_path[SOAK_SOURCE_LIGHT] = light_log;   /* not there yet */
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    (void)snprintf(want, sizeof want, " hub_log_start_bytes=%zu "
                   "light_log_start_bytes=none light_log_start_errno=2",
                   strlen(hub_first));
    assert(has(want));
    assert(soak_sample(&r, 0) == 0);
    l = line_with("event=events mono_ns=1000000000000 sample=1 source=hub");
    (void)snprintf(want, sizeof want, " lines=3 live=3 simulated=0 "
                   "unlabeled=0 long=0 no_event=0 other_event=0 "
                   "truncations=0 offset_bytes=%zu partial_bytes=%zu "
                   "ev_store_open=1 ev_accepted=2", strlen(hub_first),
                   strlen("LIVE proc=hub ev"));
    assert(strstr(l, want) != NULL);
    assert(has("event=log_error mono_ns=1000000000000 sample=1 "
               "source=light file="));
    assert(has("light.log op=open errno=2"));
    l = line_with("event=events mono_ns=1000000000000 sample=1 "
                  "source=light");
    assert(strstr(l, " lines=0 ") != NULL);
    l = line_with("event=counters mono_ns=1000000000000 sample=1 "
                  "source=hub");
    assert(strstr(l, " runs=1 counter_lines=0 unexpected_resets=0 "
                     "duplicate_samples=0 missing_values=0 valid=1 "
                     "light_received=0 ") != NULL);
    /* the data label follows what the logs said */
    assert(strncmp(line_with("event=counters"), "LIVE ", 5) == 0);

    append_file(hub_log, "ent=accepted mono_ns=5\n"
                "SIMULATED proc=hub event=heartbeat light_received=7 "
                "light_accepted=7 light_rejected=0 light_partial=0 "
                "soil_received=1 soil_accepted=1 soil_rejected=0 "
                "soil_partial=0 unknown_received=0 unknown_rejected=0 "
                "unknown_partial=0\n");
    append_file(light_log, "LIVE sensor=light event=sample seq=1\n");
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    l = line_with("event=events mono_ns=1060000000000 sample=2 "
                  "source=hub");
    assert(strncmp(l, "SIMULATED ", 10) == 0);
    assert(strstr(l, " lines=5 live=4 simulated=1 ") != NULL);
    assert(strstr(l, " ev_accepted=3 ev_heartbeat=1") != NULL);
    assert(has("sample=2 source=light file="));
    assert(strstr(line_with("event=events mono_ns=1060000000000 sample=2 "
                            "source=light"),
                  " lines=1 live=1 ") != NULL);
    assert(strstr(line_with("event=counters mono_ns=1060000000000 sample=2 "
                            "source=hub"),
                  " counter_lines=1 unexpected_resets=0 "
                  "duplicate_samples=0 missing_values=0 valid=1 "
                  "light_received=7 light_accepted=7 ") != NULL);
    /* the hub log is replaced by a shorter file */
    write_file(hub_log, "LIVE proc=hub event=accepted\n", 29);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("event=log_truncated mono_ns=1120000000000 sample=3 "
               "source=hub file="));
    assert(has("hub.log size_bytes=29 offset_bytes="));
    assert(has(" reason=shorter"));
    l = line_with("event=events mono_ns=1120000000000 sample=3 "
                  "source=hub");
    assert(strstr(l, " lines=6 ") != NULL);
    assert(strstr(l, " truncations=1 offset_bytes=29 partial_bytes=0 ") !=
           NULL);
    assert(strstr(l, " ev_accepted=4 ") != NULL);
    /* a log that fails to read keeps its totals */
    fault.pread_path = "hub.log";
    fault.pread_errno = EIO;
    append_file(hub_log, "LIVE proc=hub event=accepted\n");
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=4 source=hub file="));
    assert(has("hub.log op=pread errno=5"));
    assert(strstr(line_with("event=events mono_ns=1180000000000 sample=4 "
                            "source=hub"), " ev_accepted=4 ") != NULL);
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_log_replaced: a log renamed over by a longer file is noticed by
 * its new inode and read from byte 0. */
static void test_log_replaced(void)
{
    soak_config cfg;
    soak_recorder r;
    char hub_log[PATH_CAP];
    char next[PATH_CAP];

    setup(&cfg);
    path_of(hub_log, "%s/hub.log", temp_dir);
    path_of(next, "%s/hub.log.next", temp_dir);
    append_file(hub_log, "LIVE proc=hub event=a\n");
    cfg.log_path[SOAK_SOURCE_HUB] = hub_log;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    append_file(next, "LIVE proc=hub event=b\nLIVE proc=hub event=b\n"
                      "LIVE proc=hub event=b\n");
    assert(rename(next, hub_log) == 0);
    fault.mono_ns += 60 * NS_PER_S;
    assert(soak_sample(&r, 0) == 0);
    assert(has("event=log_truncated mono_ns=1060000000000 sample=2 "
               "source=hub file="));
    assert(has(" reason=replaced"));
    assert(has(" lines=4 live=4 "));
    assert(has(" ev_a=1 ev_b=3"));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_label_and_duplicate_writer: the logs are read before the sample
 * line, so a first SIMULATED log line labels the whole sample; two hubs
 * mark the hub's counter totals not valid. */
static void test_label_and_duplicate_writer(void)
{
    soak_config cfg;
    soak_recorder r;
    char hub_log[PATH_CAP];

    setup(&cfg);
    path_of(hub_log, "%s/hub.log", temp_dir);
    append_file(hub_log, "SIMULATED proc=hub event=store_open dir=d\n");
    cfg.log_path[SOAK_SOURCE_HUB] = hub_log;
    fake_hub(101, 250, 5000);
    fake_hub(201, 10, 7000);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(strncmp(line_with("event=sample "), "SIMULATED ", 10) == 0);
    assert(strncmp(line_with("event=duplicate "), "SIMULATED ", 10) == 0);
    assert(has(" unexpected_resets=0 duplicate_samples=1 missing_values=0 "
               "valid=0 "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    teardown();
}

/* test_simulated_flag: --simulated labels every line from the start. */
static void test_simulated_flag(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    cfg.simulated = 1;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    assert(count_of("\nSIMULATED proc=recorder ") + 1 ==
           count_of("proc=recorder "));
    assert(strncmp(read_out(), "SIMULATED proc=recorder event=start", 35) ==
           0);
    assert(!has("UNKNOWN") && !has("LIVE"));
    teardown();
}

/* test_clock_and_boot_errors: failed clocks and boot ID are logged as
 * errors; a changed boot ID is reported at stop. */
static void test_clock_and_boot_errors(void)
{
    soak_config cfg;
    soak_recorder r;
    char path[PATH_CAP];

    setup(&cfg);
    path_of(path, "%s/sys/kernel/random/boot_id", proc_dir);
    assert(unlink(path) == 0);
    fake_hub(101, 250, 5000);
    fault.clock_errno = EINVAL;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(soak_sample(&r, 0) == 0);
    assert(has("event=start mono_ns=none pid=999 boot_id=none boot_errno=2 "
               "realtime_ns=none realtime_errno=22 "));
    assert(has("cpu_pct_reason=first_sample"));
    assert(has("mono_errno=22\n"));
    fault.clock_errno = 0;
    assert(soak_sample(&r, 0) == 0);
    assert(has("sample=2 role=hub pid=101 start_ticks=5000 state=S "
               "cpu_ms=3000 cpu_pct_x100=none cpu_pct_reason=no_clock "));
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    assert(has("boot_id=none boot_errno=2 boot_changed=unknown"));
    teardown();

    setup(&cfg);
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    set_boot_id("11111111-2222-3333-4444-555555555555\n");
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == 0);
    assert(has(" boot_id=11111111-2222-3333-4444-555555555555 "
               "boot_changed=1 "));
    teardown();

    setup(&cfg);
    set_boot_id("not a boot id\n");
    assert(soak_begin(&r, &cfg, out, &fake_sys) == 0);
    assert(has("boot_id=none boot_errno=22 "));
    teardown();
}

/* test_run_loop: deadlines are absolute, a stop request takes a final
 * sample, max_samples stops without one, and late wakeups are counted. */
static void test_run_loop(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    fake_hub(101, 250, 5000);
    fault.wait_stop_after = 3;
    assert(soak_run(&r, &cfg, out, &fake_sys) == 0);
    assert(fault.waits == 3);
    assert(fault.last_deadline_ns == 1000 * NS_PER_S + 3 * 60 * NS_PER_S);
    assert(count_of("event=sample ") == 4);   /* 3 + the final one */
    assert(has("sample=4 realtime_ns="));
    assert(has(" final=1"));
    assert(has("reason=signal samples=4 late_wakeups=0 missed_samples=0 "));
    teardown();

    setup(&cfg);
    cfg.max_samples = 3;
    assert(soak_run(&r, &cfg, out, &fake_sys) == 0);
    assert(fault.waits == 2);
    assert(count_of("event=sample ") == 3);
    assert(!has(" final=1"));
    assert(has("reason=samples samples=3 "));
    teardown();

    /* a wake 150 s past its deadline skips 2 samples and keeps the grid */
    setup(&cfg);
    cfg.max_samples = 3;
    fault.wait_jump_on = 1;
    fault.wait_jump_ns = 150 * NS_PER_S;
    assert(soak_run(&r, &cfg, out, &fake_sys) == 0);
    assert(has("event=late mono_ns=1210000000000 sample=1 "
               "missed_samples=2"));
    assert(fault.last_deadline_ns == 1000 * NS_PER_S + 4 * 60 * NS_PER_S);
    assert(has("reason=samples samples=3 late_wakeups=1 missed_samples=2 "));
    teardown();

    /* the wait itself fails */
    setup(&cfg);
    fault.wait_errno = EINVAL;
    assert(soak_run(&r, &cfg, out, &fake_sys) == EINVAL);
    assert(has("event=wait_error mono_ns=1000000000000 sample=1 errno=22"));
    assert(has("reason=error samples=1 "));
    teardown();
}

/* test_output_failure: a failed write is sticky and stops the run. */
static void test_output_failure(void)
{
    soak_config cfg;
    soak_recorder r;
    FILE *ro;

    setup(&cfg);
    ro = fopen(out_path, "r");          /* writes to it fail */
    assert(ro != NULL);
    assert(soak_begin(&r, &cfg, ro, &fake_sys) == EIO);
    assert(soak_sample(&r, 0) == EIO);
    assert(soak_end(&r, SOAK_STOP_SIGNAL) == EIO);
    assert(soak_run(&r, &cfg, ro, &fake_sys) == EIO);
    assert(fault.waits == 0);
    assert(fclose(ro) == 0);
    teardown();
}

/* test_bad_config: no clock ticks or no interval is refused at begin. */
static void test_bad_config(void)
{
    soak_config cfg;
    soak_recorder r;

    setup(&cfg);
    cfg.ticks_per_s = 0;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == EINVAL);
    cfg.ticks_per_s = 100;
    cfg.interval_ns = 0;
    assert(soak_begin(&r, &cfg, out, &fake_sys) == EINVAL);
    assert(read_out()[0] == '\0');
    teardown();
}

/* args: parse a NULL-terminated list. */
static soak_args_result args(soak_options *opt, FILE *err, ...)
{
    char *argv[32];
    int argc = 0;
    va_list ap;
    char *a;

    argv[argc++] = (char *)"plant-soak-recorder";
    va_start(ap, err);
    while ((a = va_arg(ap, char *)) != NULL) {
        assert(argc < 31);
        argv[argc++] = a;
    }
    va_end(ap);
    argv[argc] = NULL;
    return soak_parse_args(argc, argv, opt, err);
}

/* test_args: defaults, every option, and each refusal. */
static void test_args(void)
{
    soak_options o;
    FILE *err = tmpfile();

    assert(err != NULL);
    assert(args(&o, err, "--out-dir", "/home/pi/soak-1", (char *)NULL) ==
           SOAK_ARGS_RUN);
    assert(strcmp(o.out_dir, "/home/pi/soak-1") == 0);
    assert(o.cfg.interval_ns == SOAK_DEFAULT_INTERVAL_NS);
    assert(o.cfg.max_samples == 0);
    assert(strcmp(o.cfg.proc_root, "/proc") == 0);
    assert(o.cfg.expect[SOAK_ROLE_HUB] && o.cfg.expect[SOAK_ROLE_LIGHT] &&
           o.cfg.expect[SOAK_ROLE_SOIL]);
    assert(!o.cfg.expect[SOAK_ROLE_SUPERVISOR]);
    assert(!o.cfg.simulated);
    assert(o.cfg.log_path[SOAK_SOURCE_HUB] == NULL);

    assert(args(&o, err, "--out-dir", "soak", "--interval-s", "1",
                "--samples", "5", "--hub-log", "h", "--light-log", "l",
                "--soil-log", "s", "--expect-supervisor", "--simulated",
                "--proc-root", "/x", (char *)NULL) == SOAK_ARGS_RUN);
    assert(o.cfg.interval_ns == NS_PER_S);
    assert(o.cfg.max_samples == 5);
    assert(strcmp(o.cfg.log_path[SOAK_SOURCE_SOIL], "s") == 0);
    assert(o.cfg.expect[SOAK_ROLE_SUPERVISOR] && o.cfg.simulated);
    assert(strcmp(o.cfg.proc_root, "/x") == 0);
    assert(args(&o, err, "--out-dir", "s", "--interval-s", "3600",
                (char *)NULL) == SOAK_ARGS_RUN);

    assert(args(&o, err, "--help", (char *)NULL) == SOAK_ARGS_HELP);
    assert(args(&o, err, (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "", (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "/tmp/soak", (char *)NULL) ==
           SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "/tmp", (char *)NULL) ==
           SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "/dev/shm/x", (char *)NULL) ==
           SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "/tmpx/ok", (char *)NULL) ==
           SOAK_ARGS_RUN);
    assert(args(&o, err, "--out-dir", "my soak", (char *)NULL) ==
           SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--hub-log", "h\tl",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(soak_path_is_ram("/dev/shm") && soak_path_is_ram("/tmp/a/b"));
    assert(!soak_path_is_ram("/home/pi/tmp"));
    assert(args(&o, err, "--out-dir", "a", "--out-dir", "b", (char *)NULL)
           == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--interval-s", "0",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--interval-s", "3601",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--interval-s", "+5",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--interval-s", "5x",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--samples", "0", (char *)NULL)
           == SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--bogus", (char *)NULL) ==
           SOAK_ARGS_ERROR);
    assert(args(&o, err, "--out-dir", "a", "--simulated", "--simulated",
                (char *)NULL) == SOAK_ARGS_ERROR);
    assert(fclose(err) == 0);
}

/* main: run every test and check no fd was left open. */
int main(void)
{
    int fds_before = open_fds();

    test_all_present();
    test_missing_and_duplicate();
    test_restart_and_pid_reuse();
    test_read_errors_are_not_zero();
    test_cpu_edges();
    test_cmdline_error_is_unknown();
    test_eintr_and_close_errors();
    test_unclassified_leftover();
    test_zombie_and_stopped();
    test_scan_failure();
    test_logs();
    test_log_replaced();
    test_label_and_duplicate_writer();
    test_simulated_flag();
    test_clock_and_boot_errors();
    test_run_loop();
    test_output_failure();
    test_bad_config();
    test_args();
    assert(open_fds() == fds_before);
    puts("SIMULATED soak recorder tests passed (fake /proc tree, fake "
         "clock and wait, test-written log lines; no real process)");
    return 0;
}
