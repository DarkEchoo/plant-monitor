#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "hub/hub.h"
#include "hub/hub_linux.h"
#include "ipc/heartbeat.h"
#include "ipc/wire.h"
#include "storage/log_writer.h"
#include "storage/record.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the plant-hub process (hub/hub_linux.h). Each test runs
 * hub_run in a forked child, in SIMULATED mode, on a fresh mkdtemp data
 * folder, and talks to it over real Unix-domain sockets. Every message
 * is SIMULATED test data built by the test; no sensor or I2C device is
 * used, and no value is a measurement. The child counts its open
 * descriptors before and after hub_run, and exits with 100 + status if
 * any was left open. Waits are generous (Valgrind on the Pi is slow).
 */

#define SEC UINT64_C(1000000000)
#define WALL_NS (UINT64_C(1700000000) * SEC)
#define PATH_CAP 512
#define TEXT_CAP 262144
#define MAX_RECORDS 64
#define WAIT_MS 20000
#define FD_SCAN_MAX 1024
#define FD_LEAK_EXIT 100

static char temp_dir[PATH_CAP];
static char text_path[PATH_CAP];
static char text[TEXT_CAP];

/* ---- helpers ---- */

/* sleep_ms: a short pause for polling. */
static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* now_ms: CLOCK_MONOTONIC in milliseconds, for test timeouts. */
static long long now_ms(void)
{
    struct timespec ts;

    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* make_temp_dir: a fresh data folder; the text log sits beside it. */
static void make_temp_dir(void)
{
    const char *base = getenv("TMPDIR");
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(temp_dir, sizeof temp_dir, "%s/hub-linux.XXXXXX", base);
    assert(n > 0 && (size_t)n < sizeof temp_dir);
    assert(mkdtemp(temp_dir) != NULL);
    n = snprintf(text_path, sizeof text_path, "%s.txt", temp_dir);
    assert(n > 0 && (size_t)n < sizeof text_path);
}

/* path_in: DIR/name into out. */
static void path_in(const char *dir, const char *name, char *out,
                    size_t cap)
{
    int n = snprintf(out, cap, "%s/%s", dir, name);

    assert(n > 0 && (size_t)n < cap);
}

/* exists: true if path exists (lstat). */
static int exists(const char *dir, const char *name)
{
    char path[PATH_CAP];
    struct stat st;

    path_in(dir, name, path, sizeof path);
    return lstat(path, &st) == 0;
}

/* remove_temp: delete what a test left in the folder, then the folder. */
static void remove_temp(void)
{
    static const char *names[] = {
        HUB_LOCK_NAME, HUB_SOCKET_NAME, "plant-0000000000000001.log",
        "SIMULATED-plant-0000000000000001.log"
    };
    char path[PATH_CAP];
    size_t i;

    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        path_in(temp_dir, names[i], path, sizeof path);
        (void)unlink(path);
    }
    assert(rmdir(temp_dir) == 0);
    (void)unlink(text_path);
}

/* read_text: the child's text log so far, NUL-terminated. */
static const char *read_text(const char *path)
{
    FILE *f = fopen(path, "r");
    size_t n = 0;

    text[0] = '\0';
    if (f == NULL) {
        return text;
    }
    n = fread(text, 1, sizeof text - 1, f);
    text[n] = '\0';
    assert(fclose(f) == 0);
    return text;
}

/*
 * text_has: true if the text log at path contains s anywhere, however
 * long the log (read in chunks that overlap by strlen(s) - 1 bytes).
 */
static int text_has(const char *path, const char *s)
{
    static char chunk[TEXT_CAP];
    size_t keep = strlen(s) - 1;
    size_t have = 0;
    FILE *f = fopen(path, "r");
    int found = 0;

    assert(keep < TEXT_CAP / 2);
    if (f == NULL) {
        return 0;
    }
    for (;;) {
        size_t n = fread(chunk + have, 1, sizeof chunk - 1 - have, f);

        if (n == 0) {
            break;
        }
        have += n;
        chunk[have] = '\0';
        if (strstr(chunk, s) != NULL) {
            found = 1;
            break;
        }
        if (have > keep) {
            memmove(chunk, chunk + have - keep, keep);
            have = keep;
        }
    }
    assert(!ferror(f));
    assert(fclose(f) == 0);
    return found;
}

/* wait_text: wait until the text log contains s; false on timeout. */
static int wait_text(const char *path, const char *s)
{
    long long end = now_ms() + WAIT_MS;

    while (now_ms() < end) {
        if (text_has(path, s)) {
            return 1;
        }
        sleep_ms(10);
    }
    return 0;
}

/* count_of: how many times s occurs in the text log at path. */
static int count_of(const char *path, const char *s)
{
    const char *p = read_text(path);
    int n = 0;

    while ((p = strstr(p, s)) != NULL) {
        n++;
        p += strlen(s);
    }
    return n;
}

/* wait_count: wait until s occurs at least n times; false on timeout. */
static int wait_count(const char *path, const char *s, int n)
{
    long long end = now_ms() + WAIT_MS;

    while (now_ms() < end) {
        if (count_of(path, s) >= n) {
            return 1;
        }
        sleep_ms(10);
    }
    return 0;
}

/* count_fds: how many descriptors below FD_SCAN_MAX are open. */
static int count_fds(void)
{
    int n = 0;
    int fd;

    for (fd = 0; fd < FD_SCAN_MAX; fd++) {
        n += fcntl(fd, F_GETFD) != -1;
    }
    return n;
}

/*
 * start_hub_hb: fork a child that runs hub_run on dir, logging to text,
 * with --heartbeat-fd hb_fd (-1: none). With stop_first, the child
 * blocks SIGTERM and raises it before hub_run, so the stop is already
 * pending when the hub starts waiting.
 */
static pid_t start_hub_hb(const char *dir, const char *text_file,
                          int simulated, int stop_first, int hb_fd)
{
    pid_t pid = fork();

    assert(pid >= 0);
    if (pid == 0) {
        hub_options opt;
        FILE *log = fopen(text_file, "w");
        int before;
        int rc;

        if (log == NULL || setvbuf(log, NULL, _IOLBF, 0) != 0) {
            _exit(90);
        }
        if (stop_first) {
            sigset_t set;

            sigemptyset(&set);
            sigaddset(&set, SIGTERM);
            if (sigprocmask(SIG_BLOCK, &set, NULL) != 0 ||
                raise(SIGTERM) != 0) {
                _exit(91);
            }
        }
        opt.data_dir = dir;
        opt.simulated = simulated;
        opt.heartbeat_fd = hb_fd;
        before = count_fds();
        rc = hub_run(&opt, log);
        if (count_fds() != before) {
            rc += FD_LEAK_EXIT;
        }
        if (fclose(log) != 0) {
            rc = 92;
        }
        _exit(rc);
    }
    return pid;
}

/* start_hub: start_hub_hb without a heartbeat descriptor. */
static pid_t start_hub(const char *dir, const char *text_file,
                       int simulated, int stop_first)
{
    return start_hub_hb(dir, text_file, simulated, stop_first, -1);
}

/* wait_exit: the child's exit status, or -1 (signal or timeout). */
static int wait_exit(pid_t pid)
{
    long long end = now_ms() + WAIT_MS;
    int status;

    while (now_ms() < end) {
        pid_t r = waitpid(pid, &status, WNOHANG);

        assert(r >= 0);
        if (r == pid) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        sleep_ms(10);
    }
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return -1;
}

/* stop_hub: SIGTERM, then the exit status. */
static int stop_hub(pid_t pid)
{
    assert(kill(pid, SIGTERM) == 0);
    return wait_exit(pid);
}

/* wait_listening: wait until the hub logged that it is listening. */
static void wait_listening(const char *text_file)
{
    assert(wait_text(text_file, " event=listening "));
}

/* connect_hub: a blocking client socket connected to dir's hub. */
static int connect_hub(const char *dir)
{
    struct sockaddr_un addr;
    struct timeval tv;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    assert(fd >= 0);
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    path_in(dir, HUB_SOCKET_NAME, addr.sun_path, sizeof addr.sun_path);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    tv.tv_sec = WAIT_MS / 1000;
    tv.tv_usec = 0;
    assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0);
    return fd;
}

/* message: a valid SIMULATED wire v1 message. */
static void message(uint8_t type, uint32_t seq,
                    uint8_t out[WIRE_MESSAGE_SIZE_BYTES])
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.record_type = type;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.wall_clock_ns = WALL_NS + seq;
    r.monotonic_ns = 5 * SEC + seq;
    r.sensor_value = type == STORAGE_RECORD_TYPE_LIGHT ? 10000 : 500;
    r.source_sequence = seq;
    assert(storage_record_encode(&r, out) == STORAGE_RECORD_OK);
}

/* send_bytes: write all of buf to fd. */
static void send_bytes(int fd, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, buf, len);

        assert(n > 0);
        buf += n;
        len -= (size_t)n;
    }
}

/* send_msg: one valid message on fd. */
static void send_msg(int fd, uint8_t type, uint32_t seq)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];

    message(type, seq, buf);
    send_bytes(fd, buf, sizeof buf);
}

/* closed_by_hub: true if a read sees end-of-file or a reset. */
static int closed_by_hub(int fd)
{
    char c;
    ssize_t n = read(fd, &c, 1);

    return n == 0 || (n < 0 && errno == ECONNRESET);
}

/* read_records: decode the SIMULATED shared log; the count. */
static size_t read_records(storage_record *out, size_t cap)
{
    char path[PATH_CAP];
    uint8_t buf[STORAGE_RECORD_SIZE_BYTES];
    FILE *f;
    size_t n = 0;

    path_in(temp_dir, hub_log_file_name(1), path, sizeof path);
    f = fopen(path, "rb");
    assert(f != NULL);
    while (fread(buf, 1, sizeof buf, f) == sizeof buf) {
        assert(n < cap);
        assert(storage_record_decode(buf, &out[n]) == STORAGE_RECORD_OK);
        n++;
    }
    assert(feof(f) && !ferror(f));
    assert(fclose(f) == 0);
    return n;
}

/* assert_clean_after_stop: socket removed, lock file kept. */
static void assert_clean_after_stop(void)
{
    assert(!exists(temp_dir, HUB_SOCKET_NAME));
    assert(exists(temp_dir, HUB_LOCK_NAME));
}

/* ---- tests ---- */

/*
 * test_two_senders: a light and a soil sender share one log with
 * hub-wide numbering; each sensor's source sequence stays in order. A
 * clean stop exits 0, leaves no descriptor open and removes the socket.
 */
static void test_two_senders(void)
{
    storage_record recs[MAX_RECORDS];
    uint64_t want_seq = 2;
    uint32_t light_next = 1;
    uint32_t soil_next = 1;
    pid_t pid;
    int light;
    int soil;
    uint32_t i;
    size_t n;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    light = connect_hub(temp_dir);
    soil = connect_hub(temp_dir);
    for (i = 1; i <= 3; i++) {
        send_msg(light, STORAGE_RECORD_TYPE_LIGHT, i);
        send_msg(soil, STORAGE_RECORD_TYPE_SOIL, i);
    }
    assert(wait_text(text_path, "sensor=light sequence="));
    assert(close(light) == 0 && close(soil) == 0);
    assert(wait_count(text_path, "reason=EOF", 2));
    assert(stop_hub(pid) == 0);

    n = read_records(recs, MAX_RECORDS);
    assert(n == 7);
    assert(recs[0].record_type == STORAGE_RECORD_TYPE_START &&
           recs[0].sequence == 1);
    for (i = 1; i < n; i++) {
        assert(recs[i].sequence == want_seq++);
        if (recs[i].record_type == STORAGE_RECORD_TYPE_LIGHT) {
            assert(recs[i].source_sequence == light_next++);
        } else {
            assert(recs[i].record_type == STORAGE_RECORD_TYPE_SOIL);
            assert(recs[i].source_sequence == soil_next++);
        }
    }
    assert(light_next == 4 && soil_next == 4);
    read_text(text_path);
    assert(strstr(text, "SIMULATED proc=hub event=boot_id ") != NULL);
    assert(strstr(text, " event=stopping ") != NULL);
    assert(strstr(text, " event=exit ") != NULL);
    assert(strstr(text, " status=0") != NULL);
    assert_clean_after_stop();
    remove_temp();
}

/*
 * test_bad_sender: a corrupt message closes only that connection; the
 * other sensor keeps working before and after.
 */
static void test_bad_sender(void)
{
    storage_record recs[MAX_RECORDS];
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    pid_t pid;
    int bad;
    int soil;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    soil = connect_hub(temp_dir);
    bad = connect_hub(temp_dir);
    send_msg(soil, STORAGE_RECORD_TYPE_SOIL, 1);
    message(STORAGE_RECORD_TYPE_LIGHT, 1, buf);
    buf[40] ^= 0x01;
    send_bytes(bad, buf, sizeof buf);
    assert(closed_by_hub(bad));
    assert(close(bad) == 0);
    send_msg(soil, STORAGE_RECORD_TYPE_SOIL, 2);
    assert(close(soil) == 0);
    assert(wait_text(text_path, "reason=EOF"));
    assert(stop_hub(pid) == 0);

    assert(read_records(recs, MAX_RECORDS) == 3);
    assert(recs[1].record_type == STORAGE_RECORD_TYPE_SOIL &&
           recs[2].source_sequence == 2);
    assert(text_has(text_path, "reason=BAD_CRC"));
    assert_clean_after_stop();
    remove_temp();
}

/* test_partial_disconnect: a partial message at end-of-file is logged. */
static void test_partial_disconnect(void)
{
    storage_record recs[MAX_RECORDS];
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    pid_t pid;
    int fd;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    message(STORAGE_RECORD_TYPE_LIGHT, 2, buf);
    send_bytes(fd, buf, 20);
    assert(close(fd) == 0);
    assert(wait_text(text_path, "partial_bytes=20 unread=none"));
    assert(stop_hub(pid) == 0);
    assert(read_records(recs, MAX_RECORDS) == 2);
    assert_clean_after_stop();
    remove_temp();
}

/*
 * test_connection_limit: with 8 connections open the ninth is accepted,
 * logged and closed; the eight still work.
 */
static void test_connection_limit(void)
{
    storage_record recs[MAX_RECORDS];
    int fds[HUB_MAX_CONNECTIONS];
    pid_t pid;
    int extra;
    int i;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        fds[i] = connect_hub(temp_dir);
    }
    assert(wait_text(text_path, "slot=7 open=8"));
    extra = connect_hub(temp_dir);
    assert(closed_by_hub(extra));
    assert(close(extra) == 0);
    assert(text_has(text_path, "event=conn_refused"));
    send_msg(fds[7], STORAGE_RECORD_TYPE_SOIL, 1);
    for (i = 0; i < HUB_MAX_CONNECTIONS; i++) {
        assert(close(fds[i]) == 0);
    }
    assert(wait_count(text_path, "reason=EOF", HUB_MAX_CONNECTIONS));
    assert(stop_hub(pid) == 0);
    assert(read_records(recs, MAX_RECORDS) == 2);
    remove_temp();
}

/*
 * test_second_hub: a second hub on the same folder finds the lock taken,
 * changes nothing and exits 1; the first keeps working.
 */
static void test_second_hub(void)
{
    storage_record recs[MAX_RECORDS];
    char text2[PATH_CAP];
    pid_t a;
    pid_t b;
    int fd;

    make_temp_dir();
    assert(snprintf(text2, sizeof text2, "%s-2.txt", temp_dir) > 0);
    a = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    b = start_hub(temp_dir, text2, 1, 0);
    assert(wait_exit(b) == 1);
    assert(text_has(text2, " event=lock_busy "));
    assert(!text_has(text2, "event=store_open"));
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    assert(close(fd) == 0);
    assert(wait_text(text_path, "reason=EOF"));
    assert(stop_hub(a) == 0);
    assert(read_records(recs, MAX_RECORDS) == 2);
    assert(unlink(text2) == 0);
    remove_temp();
}

/*
 * test_restart_same_folder: after a clean stop, a new hub on the same
 * folder recovers the log, writes START at the next sequence, and
 * numbers new readings after it; every earlier record is kept.
 */
static void test_restart_same_folder(void)
{
    storage_record recs[MAX_RECORDS];
    char text2[PATH_CAP];
    pid_t pid;
    int fd;

    make_temp_dir();
    /* Its own text file, so a wait cannot match the first run's lines. */
    assert(snprintf(text2, sizeof text2, "%s-2.txt", temp_dir) > 0);
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 2);
    assert(close(fd) == 0);
    assert(wait_text(text_path, "reason=EOF"));
    assert(stop_hub(pid) == 0);

    pid = start_hub(temp_dir, text2, 1, 0);
    wait_listening(text2);
    assert(text_has(text2, " event=store_recovery "));
    assert(text_has(text2, " result=OK stage=NONE errno=0 "
                               "size_bytes=144 valid_records=3 "));
    assert(text_has(text2, " last_valid_sequence=3 next_sequence=4"));
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    assert(close(fd) == 0);
    assert(wait_text(text2, "reason=EOF"));
    assert(stop_hub(pid) == 0);

    assert(read_records(recs, MAX_RECORDS) == 5);
    assert(recs[2].sequence == 3 && recs[2].source_sequence == 2);
    assert(recs[3].record_type == STORAGE_RECORD_TYPE_START &&
           recs[3].sequence == 4);
    assert(recs[4].sequence == 5 && recs[4].source_sequence == 1);
    assert_clean_after_stop();
    assert(unlink(text2) == 0);
    remove_temp();
}

/*
 * test_restart_after_kill: a hub killed with SIGKILL loses its unsynced
 * batch (docs/design.md, "Where readings wait") and leaves a stale
 * socket; a new hub takes the freed lock, recovers the synced START,
 * and reuses the lost readings' numbers after its own START.
 */
static void test_restart_after_kill(void)
{
    storage_record recs[MAX_RECORDS];
    char text2[PATH_CAP];
    pid_t pid;
    int fd;

    make_temp_dir();
    /* Its own text file, so a wait cannot match the first run's lines. */
    assert(snprintf(text2, sizeof text2, "%s-2.txt", temp_dir) > 0);
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 2);
    assert(wait_text(text_path, "sequence=3 source_sequence=2"));
    assert(kill(pid, SIGKILL) == 0);
    assert(wait_exit(pid) == -1);
    assert(close(fd) == 0);
    assert(exists(temp_dir, HUB_SOCKET_NAME));   /* stale */

    pid = start_hub(temp_dir, text2, 1, 0);
    wait_listening(text2);
    assert(text_has(text2, " size_bytes=48 valid_records=1 "));
    assert(text_has(text2, " next_sequence=2"));
    fd = connect_hub(temp_dir);
    send_msg(fd, STORAGE_RECORD_TYPE_LIGHT, 1);
    assert(close(fd) == 0);
    assert(wait_text(text2, "reason=EOF"));
    assert(stop_hub(pid) == 0);

    assert(read_records(recs, MAX_RECORDS) == 3);
    assert(recs[0].record_type == STORAGE_RECORD_TYPE_START);
    assert(recs[1].record_type == STORAGE_RECORD_TYPE_START &&
           recs[1].sequence == 2);
    assert(recs[2].sequence == 3 && recs[2].source_sequence == 1);
    assert_clean_after_stop();
    assert(unlink(text2) == 0);
    remove_temp();
}

/*
 * test_restart_refused_log: a log recovery cannot explain (here, two
 * all-zero records and no valid one) is left byte for byte as it was;
 * the hub exits 1 with no socket.
 */
static void test_restart_refused_log(void)
{
    uint8_t zeros[2 * STORAGE_RECORD_SIZE_BYTES];
    uint8_t after[sizeof zeros + 1];
    char path[PATH_CAP];
    FILE *f;
    pid_t pid;

    make_temp_dir();
    memset(zeros, 0, sizeof zeros);
    path_in(temp_dir, hub_log_file_name(1), path, sizeof path);
    f = fopen(path, "wb");
    assert(f != NULL && fwrite(zeros, 1, sizeof zeros, f) == sizeof zeros);
    assert(fclose(f) == 0);

    pid = start_hub(temp_dir, text_path, 1, 0);
    assert(wait_exit(pid) == 1);
    assert(text_has(text_path, " result=NO_VALID_RECORD "));
    assert(text_has(text_path, "event=store_error"));
    assert(!text_has(text_path, "event=store_open"));
    assert(!exists(temp_dir, HUB_SOCKET_NAME));
    f = fopen(path, "rb");
    assert(f != NULL);
    assert(fread(after, 1, sizeof after, f) == sizeof zeros);
    assert(fclose(f) == 0);
    assert(memcmp(after, zeros, sizeof zeros) == 0);
    remove_temp();
}

/*
 * test_mixed_logs: a folder with a log of the other mode is refused
 * before anything changes; the file is untouched and no socket appears.
 */
static void test_mixed_logs(void)
{
    static const struct {
        const char *file;
        int simulated;
    } cases[] = {
        {"plant-0000000000000001.log", 1},
        {"SIMULATED-plant-0000000000000001.log", 0}
    };
    char path[PATH_CAP];
    struct stat st;
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        FILE *f;
        pid_t pid;

        make_temp_dir();
        path_in(temp_dir, cases[i].file, path, sizeof path);
        f = fopen(path, "w");
        assert(f != NULL && fputs("x", f) >= 0 && fclose(f) == 0);
        pid = start_hub(temp_dir, text_path, cases[i].simulated, 0);
        assert(wait_exit(pid) == 1);
        assert(text_has(text_path, " event=mixed_logs "));
        assert(!exists(temp_dir, HUB_SOCKET_NAME));
        assert(stat(path, &st) == 0 && st.st_size == 1);
        remove_temp();
    }
}

/*
 * test_drain_on_stop: readings already queued when the stop arrives are
 * stored by the shutdown drain, both on an open connection and on one
 * the kernel queued but the hub had not accepted. The hub is frozen
 * (SIGSTOP) while the data is queued, so only the drain can read it.
 * Both connections are still open at shutdown, so their later readings
 * are logged as unknown.
 */
static void test_drain_on_stop(void)
{
    storage_record recs[MAX_RECORDS];
    pid_t pid;
    int open_conn;
    int queued_conn;
    int status;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    open_conn = connect_hub(temp_dir);
    assert(wait_text(text_path, " event=conn_open "));
    assert(kill(pid, SIGSTOP) == 0);
    assert(waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status));
    send_msg(open_conn, STORAGE_RECORD_TYPE_LIGHT, 1);
    send_msg(open_conn, STORAGE_RECORD_TYPE_LIGHT, 2);
    queued_conn = connect_hub(temp_dir);
    send_msg(queued_conn, STORAGE_RECORD_TYPE_SOIL, 1);
    assert(kill(pid, SIGTERM) == 0);
    assert(kill(pid, SIGCONT) == 0);
    assert(wait_exit(pid) == 0);
    assert(close(open_conn) == 0 && close(queued_conn) == 0);

    assert(read_records(recs, MAX_RECORDS) == 4);
    assert(count_of(text_path, "reason=SHUTDOWN") == 2);
    assert(count_of(text_path, "unread=unknown") == 2);
    assert(text_has(text_path, "sensor=soil sequence="));
    assert_clean_after_stop();
    remove_temp();
}

/*
 * test_stop_under_load: a sender that never pauses cannot hold off a
 * stop: the hub drains for at most 2 s and exits cleanly, logging the
 * flooding connection's later readings as unknown.
 */
static void test_stop_under_load(void)
{
    long long sent_stop;
    pid_t pid;
    pid_t flood;
    int status;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    flood = fork();
    assert(flood >= 0);
    if (flood == 0) {
        /* 85 messages (4080 bytes) per write keep data always queued,
         * so the hub's waits keep finding it ready. */
        static uint8_t buf[85 * WIRE_MESSAGE_SIZE_BYTES];
        long long end = now_ms() + WAIT_MS;
        uint32_t seq = 1;
        size_t k;
        int fd;

        (void)signal(SIGPIPE, SIG_IGN);
        fd = connect_hub(temp_dir);
        while (now_ms() < end) {
            for (k = 0; k < 85; k++) {
                message(STORAGE_RECORD_TYPE_LIGHT, seq++,
                        buf + k * WIRE_MESSAGE_SIZE_BYTES);
            }
            if (write(fd, buf, sizeof buf) != (ssize_t)sizeof buf) {
                break;   /* the hub closed the connection */
            }
        }
        (void)close(fd);
        _exit(0);
    }
    assert(wait_text(text_path, "sensor=light sequence="));
    sent_stop = now_ms();
    assert(stop_hub(pid) == 0);
    assert(now_ms() - sent_stop < 8000);
    assert(kill(flood, SIGKILL) == 0 || errno == ESRCH);
    assert(waitpid(flood, &status, 0) == flood);
    assert(text_has(text_path, " event=stopping "));
    assert(text_has(text_path, "unread=unknown"));
    assert_clean_after_stop();
    remove_temp();
}

/* mono_of: the mono_ns value on the first line containing event. */
static unsigned long long mono_of(const char *path, const char *event)
{
    const char *line = strstr(read_text(path), event);
    const char *m;

    assert(line != NULL);
    m = strstr(line, "mono_ns=");
    assert(m != NULL);
    return strtoull(m + 8, NULL, 10);
}

/*
 * test_line_times: a line logged after a long wait carries the time it
 * happened, not the time read before the wait; and a stop that arrives
 * during an idle wait ends it at once.
 */
static void test_line_times(void)
{
    unsigned long long listening;
    unsigned long long stopping;
    long long sent_stop;
    pid_t pid;

    make_temp_dir();
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    sleep_ms(1500);
    sent_stop = now_ms();
    assert(stop_hub(pid) == 0);
    /* An idle hub stops at once, not at its next 10 s heartbeat. */
    assert(now_ms() - sent_stop < 5000);
    listening = mono_of(text_path, " event=listening ");
    stopping = mono_of(text_path, " event=stopping ");
    assert(stopping >= listening + 1000000000ULL);
    remove_temp();
}

/*
 * test_stop_before_wait: a stop that is already pending when the hub
 * starts is not lost: the hub stops well before its 10 s heartbeat.
 */
static void test_stop_before_wait(void)
{
    storage_record recs[MAX_RECORDS];
    long long start;
    pid_t pid;

    make_temp_dir();
    start = now_ms();
    pid = start_hub(temp_dir, text_path, 1, 1);
    assert(wait_exit(pid) == 0);
    assert(now_ms() - start < 8000);
    assert(read_records(recs, MAX_RECORDS) == 1);   /* START */
    assert(text_has(text_path, " event=stopping "));
    assert_clean_after_stop();
    remove_temp();
}

/*
 * test_socket_path: a stale socket is removed and replaced; a non-socket
 * hub.sock is refused and kept; a path too long for sun_path is refused.
 */
static void test_socket_path(void)
{
    struct sockaddr_un addr;
    char path[PATH_CAP];
    char longdir[PATH_CAP];
    struct stat st;
    FILE *f;
    pid_t pid;
    int fd;

    make_temp_dir();
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    path_in(temp_dir, HUB_SOCKET_NAME, addr.sun_path, sizeof addr.sun_path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    assert(bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    assert(close(fd) == 0);   /* a stale socket file stays behind */
    pid = start_hub(temp_dir, text_path, 1, 0);
    wait_listening(text_path);
    assert(text_has(text_path, " event=stale_socket_removed "));
    assert(stop_hub(pid) == 0);
    remove_temp();

    make_temp_dir();
    path_in(temp_dir, HUB_SOCKET_NAME, path, sizeof path);
    f = fopen(path, "w");
    assert(f != NULL && fclose(f) == 0);
    pid = start_hub(temp_dir, text_path, 1, 0);
    assert(wait_exit(pid) == 1);
    assert(text_has(text_path, " event=socket_path_not_socket "));
    assert(lstat(path, &st) == 0 && S_ISREG(st.st_mode));
    remove_temp();

    make_temp_dir();
    memset(longdir, 'd', 120);
    longdir[120] = '\0';
    path_in(temp_dir, longdir, path, sizeof path);
    assert(mkdir(path, 0700) == 0);
    pid = start_hub(path, text_path, 1, 0);
    assert(wait_exit(pid) == 1);
    assert(text_has(text_path, " event=socket_path_too_long "));
    assert(!exists(path, HUB_LOCK_NAME));
    assert(rmdir(path) == 0);
    remove_temp();
}

/* test_args: the command line. */
static void test_args(void)
{
    char a0[] = "plant-hub";
    char a1[] = "--data-dir";
    char a2[] = "/data";
    char a3[] = "--simulated";
    char a4[] = "--help";
    char a5[] = "--bogus";
    char *run[] = {a0, a1, a2, a3, NULL};
    char *live[] = {a0, a1, a2, NULL};
    char *help[] = {a0, a4, NULL};
    char *none[] = {a0, NULL};
    char *bad[] = {a0, a5, NULL};
    char *missing[] = {a0, a1, NULL};
    hub_options opt;
    FILE *err = tmpfile();

    assert(err != NULL);
    assert(hub_parse_args(4, run, &opt, err) == HUB_ARGS_RUN);
    assert(strcmp(opt.data_dir, "/data") == 0 && opt.simulated == 1);
    assert(hub_parse_args(3, live, &opt, err) == HUB_ARGS_RUN);
    assert(opt.simulated == 0);
    assert(hub_parse_args(2, help, &opt, err) == HUB_ARGS_HELP);
    assert(hub_parse_args(1, none, &opt, err) == HUB_ARGS_ERROR);
    assert(hub_parse_args(2, bad, &opt, err) == HUB_ARGS_ERROR);
    assert(hub_parse_args(2, missing, &opt, err) == HUB_ARGS_ERROR);
    assert(fclose(err) == 0);
}

/* parse_hb: hub_parse_args on "--data-dir /data --heartbeat-fd value". */
static hub_args_result parse_hb(const char *value, hub_options *opt)
{
    char a0[] = "plant-hub";
    char a1[] = "--data-dir";
    char a2[] = "/data";
    char a3[] = "--heartbeat-fd";
    char a4[32];
    char *argv[] = {a0, a1, a2, a3, a4, NULL};
    FILE *err = tmpfile();
    hub_args_result r;
    int n = snprintf(a4, sizeof a4, "%s", value);

    assert(n >= 0 && (size_t)n < sizeof a4);
    assert(err != NULL);
    r = hub_parse_args(5, argv, opt, err);
    assert(fclose(err) == 0);
    return r;
}

/*
 * test_args_heartbeat_fd: --heartbeat-fd takes one decimal descriptor
 * from 3 up (0-2 are stdin, stdout and stderr); without it the hub sends
 * no heartbeats (heartbeat_fd -1).
 */
static void test_args_heartbeat_fd(void)
{
    static const char *const bad[] = {
        "0", "1", "2", "-3", "+3", "03", "3x", "x", "", " 3",
        "2147483648", "99999999999999999999"
    };
    char a0[] = "plant-hub";
    char a1[] = "--data-dir";
    char a2[] = "/data";
    char a3[] = "--heartbeat-fd";
    char a4[] = "3";
    char a5[] = "4";
    char *missing[] = {a0, a1, a2, a3, NULL};
    char *twice[] = {a0, a1, a2, a3, a4, a3, a5, NULL};
    char *none[] = {a0, a1, a2, NULL};
    hub_options opt;
    FILE *err = tmpfile();
    size_t i;

    assert(err != NULL);
    assert(hub_parse_args(3, none, &opt, err) == HUB_ARGS_RUN);
    assert(opt.heartbeat_fd == -1);
    assert(parse_hb("3", &opt) == HUB_ARGS_RUN && opt.heartbeat_fd == 3);
    assert(parse_hb("17", &opt) == HUB_ARGS_RUN && opt.heartbeat_fd == 17);
    assert(parse_hb("2147483647", &opt) == HUB_ARGS_RUN &&
           opt.heartbeat_fd == 2147483647);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        assert(parse_hb(bad[i], &opt) == HUB_ARGS_ERROR);
    }
    assert(hub_parse_args(4, missing, &opt, err) == HUB_ARGS_ERROR);
    assert(hub_parse_args(7, twice, &opt, err) == HUB_ARGS_ERROR);
    assert(fclose(err) == 0);
}

/* ---- heartbeats to plant-supervisor (--heartbeat-fd) ---- */

/* pipe_nonblock: a pipe whose read end (fds[0]) is non-blocking. */
static void pipe_nonblock(int fds[2])
{
    int fl;

    assert(pipe(fds) == 0);
    fl = fcntl(fds[0], F_GETFL);
    assert(fl != -1 && fcntl(fds[0], F_SETFL, fl | O_NONBLOCK) == 0);
}

/*
 * read_hb: wait for one whole 16-byte message on the non-blocking read
 * end fd; 1 and the bytes in out, 0 at end-of-file, -1 on timeout.
 */
static int read_hb(int fd, uint8_t out[HEARTBEAT_MESSAGE_BYTES],
                   long long wait_ms)
{
    long long end = now_ms() + wait_ms;
    size_t have = 0;

    while (now_ms() < end) {
        ssize_t n = read(fd, out + have, HEARTBEAT_MESSAGE_BYTES - have);

        if (n > 0) {
            have += (size_t)n;
            if (have == HEARTBEAT_MESSAGE_BYTES) {
                return 1;
            }
            continue;
        }
        if (n == 0) {
            assert(have == 0);   /* never a partial message */
            return 0;
        }
        assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        sleep_ms(10);
    }
    return -1;
}

/* decode_hub: the message must be a valid OK heartbeat from the hub. */
static uint64_t decode_hub(const uint8_t msg[HEARTBEAT_MESSAGE_BYTES])
{
    heartbeat_message m;

    assert(heartbeat_decode(msg, HEARTBEAT_PROCESS_HUB, &m) ==
           HEARTBEAT_VALID);
    assert(m.process == HEARTBEAT_PROCESS_HUB);
    assert(m.state == HEARTBEAT_STATE_OK);
    assert(m.mono_ns != 0);
    return m.mono_ns;
}

/*
 * test_heartbeat_pipe: with --heartbeat-fd the hub sends a valid
 * contract v1 message (process 3, state OK) with its first heartbeat,
 * well before the supervisor's 60 s startup deadline, then one every
 * 10 s, one per text log heartbeat line. A hand-made blocking pipe is
 * made non-blocking. A clean stop still exits 0 with no descriptor left
 * open and sends no partial message.
 */
static void test_heartbeat_pipe(void)
{
    uint8_t msg[HEARTBEAT_MESSAGE_BYTES];
    uint64_t first_ns;
    uint64_t second_ns;
    char want[96];
    long long start;
    int fds[2];
    int n;
    int messages = 2;
    int fl;
    pid_t pid;
    int r;

    make_temp_dir();
    pipe_nonblock(fds);
    fl = fcntl(fds[1], F_GETFL);
    assert(fl != -1 && (fl & O_NONBLOCK) == 0);   /* the hub sets it */
    start = now_ms();
    pid = start_hub_hb(temp_dir, text_path, 1, 0, fds[1]);
    n = snprintf(want, sizeof want, " event=heartbeat_fd mono_ns=");
    assert(n > 0 && (size_t)n < sizeof want);
    assert(wait_text(text_path, want));
    /* The flag is on the pipe's shared open file description, so the
     * parent sees what the hub set. */
    fl = fcntl(fds[1], F_GETFL);
    assert(fl != -1 && (fl & O_NONBLOCK) != 0);
    n = snprintf(want, sizeof want, " fd=%d process=hub ", fds[1]);
    assert(n > 0 && (size_t)n < sizeof want);
    assert(text_has(text_path, want));
    assert(close(fds[1]) == 0);   /* end-of-file once the hub exits */

    assert(read_hb(fds[0], msg, WAIT_MS) == 1);
    assert(now_ms() - start < 60000);
    first_ns = decode_hub(msg);
    /* Stamped with the time on its text log heartbeat line. */
    n = snprintf(want, sizeof want, " event=heartbeat mono_ns=%llu ",
                 (unsigned long long)first_ns);
    assert(n > 0 && (size_t)n < sizeof want);
    assert(wait_text(text_path, want));
    wait_listening(text_path);

    /* The next one comes on the 10 s schedule, not sooner. */
    assert(read_hb(fds[0], msg, WAIT_MS) == 1);
    second_ns = decode_hub(msg);
    /* The schedule is anchored at the clock read before recovery and the
     * START sync (hub_open), which is after the hub_start line; the first
     * message is stamped after them. So the second is due 10 s after
     * hub_start or later, which can be under 10 s after the first (seen
     * under Valgrind), and must be well within the supervisor's 30 s. */
    assert(second_ns >= mono_of(text_path, " event=hub_start ") + 10 * SEC);
    assert(second_ns > first_ns);
    assert(second_ns < first_ns + 15 * SEC);
    n = snprintf(want, sizeof want, " event=heartbeat mono_ns=%llu ",
                 (unsigned long long)second_ns);
    assert(n > 0 && (size_t)n < sizeof want);
    assert(wait_text(text_path, want));

    assert(stop_hub(pid) == 0);
    while ((r = read_hb(fds[0], msg, WAIT_MS)) == 1) {
        (void)decode_hub(msg);
        messages++;
    }
    assert(r == 0);
    assert(close(fds[0]) == 0);
    /* One pipe message per heartbeat line. */
    assert(count_of(text_path, " event=heartbeat ") == messages);
    assert(!text_has(text_path, " event=heartbeat_pipe_"));
    assert(text_has(text_path, " event=exit mono_ns="));
    assert(text_has(text_path, " status=0"));
    assert_clean_after_stop();
    remove_temp();
}

/*
 * expect_bad_fd: the hub given descriptor fd exits 2 and logs reason,
 * before it takes the lock or touches the data folder.
 */
static void expect_bad_fd(int fd, const char *reason)
{
    char want[64];
    int n = snprintf(want, sizeof want, " reason=%s", reason);
    pid_t pid;

    assert(n > 0 && (size_t)n < sizeof want);
    make_temp_dir();
    pid = start_hub_hb(temp_dir, text_path, 1, 0, fd);
    assert(wait_exit(pid) == 2);
    assert(text_has(text_path, " event=heartbeat_fd_invalid "));
    assert(text_has(text_path, want));
    assert(text_has(text_path, " status=2"));
    assert(!exists(temp_dir, HUB_LOCK_NAME));
    assert(!exists(temp_dir, HUB_SOCKET_NAME));
    assert(!exists(temp_dir, "SIMULATED-plant-0000000000000001.log"));
    remove_temp();
}

/*
 * test_heartbeat_bad_fd: a descriptor that is not open, is open only for
 * reading, or is not a pipe is a configuration error: exit 2 (which the
 * supervisor never restarts), nothing created in the data folder.
 */
static void test_heartbeat_bad_fd(void)
{
    char path[PATH_CAP];
    int fds[2];
    int closed;
    int file;

    /* High, so the child's own fopen cannot reuse the number. */
    closed = FD_SCAN_MAX - 1;
    assert(fcntl(closed, F_GETFD) == -1 && errno == EBADF);
    expect_bad_fd(closed, "not_open");

    assert(pipe(fds) == 0);
    expect_bad_fd(fds[0], "not_writable");
    assert(close(fds[0]) == 0 && close(fds[1]) == 0);

    make_temp_dir();
    path_in(temp_dir, "not-a-pipe", path, sizeof path);
    file = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(file >= 3);
    assert(unlink(path) == 0 && rmdir(temp_dir) == 0);
    expect_bad_fd(file, "not_pipe");
    assert(close(file) == 0);
}

/*
 * test_heartbeat_pipe_full: a supervisor that is not reading (the pipe
 * is full) costs the hub only that heartbeat: heartbeat_pipe_full is
 * logged, the hub keeps running and stops cleanly.
 */
static void test_heartbeat_pipe_full(void)
{
    uint8_t fill[4096];
    int fds[2];
    int fl;
    pid_t pid;

    make_temp_dir();
    assert(pipe(fds) == 0);
    fl = fcntl(fds[1], F_GETFL);
    assert(fl != -1 && fcntl(fds[1], F_SETFL, fl | O_NONBLOCK) == 0);
    memset(fill, 0, sizeof fill);
    while (write(fds[1], fill, sizeof fill) > 0) {
    }
    assert(errno == EAGAIN || errno == EWOULDBLOCK);
    /* Room for less than one message: the 16-byte write must fail. */
    while (write(fds[1], fill, 1) == 1) {
    }
    assert(errno == EAGAIN || errno == EWOULDBLOCK);
    pid = start_hub_hb(temp_dir, text_path, 1, 0, fds[1]);
    assert(wait_text(text_path, " event=heartbeat_pipe_full "));
    wait_listening(text_path);
    assert(text_has(text_path, " skipped_full=1"));
    assert(stop_hub(pid) == 0);
    assert(!text_has(text_path, " event=heartbeat_pipe_failed "));
    assert(close(fds[0]) == 0 && close(fds[1]) == 0);
    assert_clean_after_stop();
    remove_temp();
}

/*
 * test_heartbeat_pipe_closed: with the supervisor gone (no reader), the
 * write fails with EPIPE (SIGPIPE is ignored, so the hub is not killed):
 * heartbeat_pipe_failed is logged and the hub exits 1, still closing
 * its log and leaving no descriptor open.
 */
static void test_heartbeat_pipe_closed(void)
{
    char want[32];
    int fds[2];
    int n;
    pid_t pid;

    make_temp_dir();
    assert(pipe(fds) == 0);
    assert(close(fds[0]) == 0);
    pid = start_hub_hb(temp_dir, text_path, 1, 0, fds[1]);
    assert(wait_exit(pid) == 1);
    assert(close(fds[1]) == 0);
    n = snprintf(want, sizeof want, " errno=%d ", EPIPE);
    assert(n > 0 && (size_t)n < sizeof want);
    assert(text_has(text_path, " event=heartbeat_pipe_failed "));
    assert(text_has(text_path, want));
    assert(text_has(text_path, " event=store_close "));
    assert(text_has(text_path, " status=1"));
    assert(!exists(temp_dir, HUB_SOCKET_NAME));
    remove_temp();
}

/* main: run every SIMULATED hub process test; abort on the first failure. */
int main(void)
{
    test_args();
    test_args_heartbeat_fd();
    test_two_senders();
    test_bad_sender();
    test_partial_disconnect();
    test_connection_limit();
    test_second_hub();
    test_restart_same_folder();
    test_restart_after_kill();
    test_restart_refused_log();
    test_mixed_logs();
    test_stop_before_wait();
    test_drain_on_stop();
    test_stop_under_load();
    test_line_times();
    test_socket_path();
    test_heartbeat_pipe();
    test_heartbeat_bad_fd();
    test_heartbeat_pipe_full();
    test_heartbeat_pipe_closed();

    puts("SIMULATED hub process tests passed (forked plant-hub core on real "
         "Unix-domain sockets in a temporary folder; hand-built messages; "
         "no sensor or I2C device used)");
    return 0;
}
