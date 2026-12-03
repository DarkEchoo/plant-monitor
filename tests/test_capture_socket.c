#define _POSIX_C_SOURCE 200809L
/* macOS hides mkdtemp in strict POSIX mode; Linux ignores this. */
#define _DARWIN_C_SOURCE

#include "capture_socket.h"
#include "../src/capture_socket_sys.h"
#include "ipc/wire.h"
#include "sensors/capture.h"
#include "sensors/i2c_mock.h"
#include "storage/record.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Sender-side tests for the capture socket sink. Every sample is
 * SIMULATED: built by the test, or produced by capture_run from a
 * scripted i2c_mock device and a fake clock. No sensor, /dev/i2c device
 * or hub process is used.
 *
 * - Real sockets: a test listener on a real Unix-domain socket in a fresh
 *   mkdtemp folder. What it receives is checked with the shared wire v1
 *   module (wire_stream, the hub's own checks), so these tests also show
 *   that every message the sink sends passes the hub's contract.
 * - Injected failures: a scripted syscall table (capture_socket_sys) for
 *   results a real socket cannot produce on demand (EINPROGRESS, partial
 *   sends, ECONNRESET, close failures).
 * Every test checks that it leaves no descriptor open.
 */

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))
#define SEC INT64_C(1000000000)
#define PATH_CAP 512
#define LOG_CAP 65536
#define MAX_RECORDS 128
#define MAX_STEPS 96
#define FD_SCAN_LIMIT 1024
#define POLL_MS 2000

/* ---- helpers: descriptors, temp folder, text log ---- */

/* open_fd_count: descriptors open in this process (below the limit). */
static int open_fd_count(void)
{
    int n = 0;
    int fd;

    for (fd = 0; fd < FD_SCAN_LIMIT; fd++) {
        if (fcntl(fd, F_GETFD) != -1) {
            n++;
        }
    }
    return n;
}

static char temp_dir[PATH_CAP];
static char sock_path[PATH_CAP];

/*
 * make_temp_dir: a fresh folder for the socket. The socket path must fit
 * in sun_path; if TMPDIR makes it too long, say so instead of failing an
 * unrelated assertion later.
 */
static void make_temp_dir(void)
{
    const char *base = getenv("TMPDIR");
    struct sockaddr_un probe;
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(temp_dir, sizeof temp_dir, "%s/cap-sock.XXXXXX", base);
    assert(n > 0 && (size_t)n < sizeof temp_dir);
    assert(mkdtemp(temp_dir) != NULL);
    n = snprintf(sock_path, sizeof sock_path, "%s/hub.sock", temp_dir);
    assert(n > 0 && (size_t)n < sizeof sock_path);
    if ((size_t)n >= sizeof probe.sun_path) {
        fprintf(stderr, "test_capture_socket: socket path '%s' is %d bytes, "
                        "longer than sun_path allows (%zu); set TMPDIR to "
                        "a shorter folder\n", sock_path, n,
                sizeof probe.sun_path - 1);
        assert(rmdir(temp_dir) == 0);
        exit(1);
    }
}

/* remove_temp: the socket (if any) and the folder. */
static void remove_temp(void)
{
    if (unlink(sock_path) != 0) {
        assert(errno == ENOENT);
    }
    assert(rmdir(temp_dir) == 0);
}

/* log_text: everything written to log so far, as one string. */
static const char *log_text(FILE *log)
{
    static char buf[LOG_CAP];
    long end;
    size_t n;

    assert(fflush(log) == 0);
    end = ftell(log);
    assert(end >= 0 && (size_t)end < sizeof buf);
    rewind(log);
    n = fread(buf, 1, (size_t)end, log);
    assert(n == (size_t)end);
    buf[n] = '\0';
    assert(fseek(log, 0, SEEK_END) == 0);
    return buf;
}

/* count_text: occurrences of needle in hay. */
static unsigned count_text(const char *hay, const char *needle)
{
    unsigned n = 0;
    const char *p = hay;

    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += strlen(needle);
    }
    return n;
}

/* bad_log: a stream whose every write fails (opened read-only). */
static FILE *bad_log(void)
{
    char path[PATH_CAP];
    FILE *fp;

    assert(snprintf(path, sizeof path, "%s/ro.txt", temp_dir) > 0);
    fp = fopen(path, "w");
    assert(fp != NULL && fclose(fp) == 0);
    fp = fopen(path, "r");
    assert(fp != NULL);
    assert(unlink(path) == 0);
    return fp;
}

/* ---- helpers: a fake clock and hand-built samples ---- */

typedef struct {
    int64_t now_ns;
    int clock_errno;
} clock_fake;

/* clk_read: a monotonic (and wall) clock that steps 1 ms per read. */
static int clk_read(void *ctx, capture_clock clock, struct timespec *out)
{
    clock_fake *c = ctx;

    (void)clock;
    if (c->clock_errno != 0) {
        return c->clock_errno;
    }
    c->now_ns += SEC / 1000;
    out->tv_sec = (time_t)(c->now_ns / SEC);
    out->tv_nsec = (long)(c->now_ns % SEC);
    return 0;
}

/* fake_env: SIMULATED, with only the clock set (the sink needs no more). */
static capture_env fake_env(clock_fake *c)
{
    capture_env env;

    memset(&env, 0, sizeof env);
    env.read_clock = clk_read;
    env.ctx = c;
    env.is_simulated = 1;
    return env;
}

/* light_sample: a valid SIMULATED light sample with source sequence seq. */
static capture_sample light_sample(uint32_t seq)
{
    capture_sample s;

    memset(&s, 0, sizeof s);
    s.sensor = CAPTURE_SENSOR_LIGHT;
    s.is_simulated = 1;
    s.phase = CAPTURE_PHASE_MEASURE;
    s.unit = CAPTURE_UNIT_MILLILUX;
    s.valid = 1;
    s.value = 10000;
    s.has_raw_count = 1;
    s.raw_count = 12;
    s.stage_name = "none";
    s.sequence = seq;
    s.wall_ns = INT64_C(1700000000) * SEC + seq;
    s.mono_ns = 5 * SEC + (int64_t)seq * 10 * SEC;
    s.clock_trust = CAPTURE_CLOCK_UNTRUSTED;
    s.tick = seq;
    return s;
}

/* light_cfg: the proposed light configuration. */
static capture_config light_cfg(void)
{
    capture_config cfg;

    capture_config_proposed(&cfg, CAPTURE_SENSOR_LIGHT, 1, 0x23);
    return cfg;
}

/* check_counts: the counters, and sampled == accepted + dropped. */
static void check_counts(const capture_socket *cs, uint64_t sampled,
                         uint64_t accepted, uint64_t dropped)
{
    assert(cs->counts.sampled == sampled);
    assert(cs->counts.socket_accepted == accepted);
    assert(cs->counts.dropped == dropped);
    assert(cs->counts.sampled ==
           cs->counts.socket_accepted + cs->counts.dropped);
}

/* ---- helpers: a real test listener ---- */

/* listen_at: a listening AF_UNIX stream socket on sock_path. */
static int listen_at(int backlog)
{
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    assert(fd >= 0);
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, sock_path, strlen(sock_path) + 1);
    assert(bind(fd, (struct sockaddr *)&a, sizeof a) == 0);
    assert(listen(fd, backlog) == 0);
    return fd;
}

/* nothing_pending: no connection is waiting on the listener. */
static int nothing_pending(int lfd)
{
    struct pollfd p = {lfd, POLLIN, 0};

    return poll(&p, 1, 0) == 0;
}

/* accept_one: wait for and accept one connection. */
static int accept_one(int lfd)
{
    struct pollfd p = {lfd, POLLIN, 0};
    int fd;

    assert(poll(&p, 1, POLL_MS) == 1);
    fd = accept(lfd, NULL, NULL);
    assert(fd >= 0);
    return fd;
}

/*
 * receive: read everything queued on fd (non-blocking) and decode it with
 * the hub's own wire_stream in SIMULATED mode. Every message must pass;
 * no partial message may be left. Returns how many records were decoded.
 */
static size_t receive(int fd, storage_record *out, size_t cap)
{
    static uint8_t buf[MAX_RECORDS * WIRE_MESSAGE_SIZE_BYTES + 1];
    size_t have = 0;
    size_t off = 0;
    size_t k = 0;
    wire_stream st;
    int fl = fcntl(fd, F_GETFL);

    assert(fl != -1 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0);
    for (;;) {
        ssize_t n = read(fd, buf + have, sizeof buf - have);

        if (n > 0) {
            have += (size_t)n;
            assert(have < sizeof buf);
            continue;
        }
        assert(n == 0 || errno == EAGAIN || errno == EWOULDBLOCK);
        break;
    }
    wire_stream_init(&st, 1);
    while (off < have) {
        size_t used = 0;
        storage_record r;
        wire_result w = wire_stream_next(&st, buf + off, have - off, &used,
                                         &r);

        off += used;
        assert(w == WIRE_OK);
        assert(k < cap);
        out[k++] = r;
    }
    assert(wire_stream_partial_bytes(&st) == 0);
    return k;
}

/* ---- open ---- */

/* test_open: arguments, the path limit, and the start line. */
static void test_open(void)
{
    int before = open_fd_count();
    char long_path[sizeof(((struct sockaddr_un *)0)->sun_path) + 8];
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    FILE *log = tmpfile();
    const char *text;
    int with_log;   /* the baseline while the test's log is open */

    assert(log != NULL);
    with_log = open_fd_count();
    assert(capture_socket_open(NULL, log, sock_path, &cfg, &env, 0) ==
           EINVAL);
    assert(capture_socket_open(&cs, NULL, sock_path, &cfg, &env, 0) ==
           EINVAL);
    assert(capture_socket_open(&cs, log, NULL, &cfg, &env, 0) == EINVAL);
    assert(capture_socket_open(&cs, log, "", &cfg, &env, 0) == EINVAL);
    assert(capture_socket_open(&cs, log, sock_path, NULL, &env, 0) ==
           EINVAL);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, NULL, 0) ==
           EINVAL);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, -1) ==
           EINVAL);

    /* Exactly sun_path bytes has no room for the ending zero byte. */
    memset(long_path, 'a', sizeof long_path);
    long_path[0] = '/';
    long_path[sizeof(((struct sockaddr_un *)0)->sun_path)] = '\0';
    assert(capture_socket_open(&cs, log, long_path, &cfg, &env, 0) ==
           ENAMETOOLONG);
    text = log_text(log);
    assert(strstr(text, "SIMULATED sensor=light event=hub_sink_error "
                        "transport=hub-socket") != NULL);
    assert(strstr(text, " reason=path_too_long") != NULL);

    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env,
                               CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES) == 0);
    text = log_text(log);
    assert(strstr(text, "SIMULATED sensor=light event=hub_sink_open "
                        "transport=hub-socket mono_ns=") != NULL);
    assert(strstr(text, " pid=") != NULL && strstr(text, " boot_id=") != NULL);
    assert(strstr(text, " sndbuf_request=4096") != NULL);
    /* Not connected until there is a reading to send. */
    assert(cs.fd == -1 && open_fd_count() == with_log);
    check_counts(&cs, 0, 0, 0);
    assert(capture_socket_close(&cs) == 0);
    text = log_text(log);
    assert(strstr(text, "event=hub_counts transport=hub-socket") != NULL);
    assert(strstr(text, " reason=close sampled=0 socket_accepted=0 "
                        "dropped=0") != NULL);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/* ---- real sockets ---- */

/*
 * test_send_received: the sink connects at the first reading, sends each
 * reading as one wire v1 message, and the hub's checks accept them all.
 */
static void test_send_received(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    storage_record got[MAX_RECORDS];
    FILE *log = tmpfile();
    const char *text;
    int lfd;
    int cfd;
    uint32_t i;

    assert(log != NULL);
    lfd = listen_at(4);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env,
                               CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES) == 0);
    assert(nothing_pending(lfd));   /* no connection before a reading */
    for (i = 1; i <= 3; i++) {
        capture_sample s = light_sample(i);

        assert(capture_socket_emit_sample(&cs, &s) == 0);
        check_counts(&cs, i, i, 0);
    }
    assert(cs.counts.connects == 1 && cs.counts.resends == 0);
    /* The real descriptor is non-blocking and close-on-exec. */
    assert(cs.fd >= 0);
    assert((fcntl(cs.fd, F_GETFL) & O_NONBLOCK) != 0);
    assert((fcntl(cs.fd, F_GETFD) & FD_CLOEXEC) != 0);
    cfd = accept_one(lfd);
    assert(receive(cfd, got, MAX_RECORDS) == 3);
    for (i = 0; i < 3; i++) {
        assert(got[i].record_type == STORAGE_RECORD_TYPE_LIGHT);
        assert(got[i].sequence == 0 && got[i].source_sequence == i + 1);
        assert(got[i].flags & STORAGE_FLAG_VALID);
        assert(got[i].flags & STORAGE_FLAG_SIMULATED);
        assert(got[i].sensor_value == 10000);
    }
    text = log_text(log);
    assert(count_text(text, " event=hub_connect ") == 1);
    assert(strstr(text, " attempt=initial sndbuf_requested=4096 "
                        "sndbuf_actual=") != NULL);
    assert(strstr(text, "sndbuf_actual=none") == NULL);
    assert(count_text(text, " event=sample ") == 3);
    assert(count_text(text, " event=hub_drop ") == 0);

    assert(capture_socket_close(&cs) == 0);
    text = log_text(log);
    assert(strstr(text, " event=hub_disconnect ") != NULL);
    assert(strstr(text, " reason=shutdown") != NULL);
    assert(strstr(text, " reason=close sampled=3 socket_accepted=3 "
                        "dropped=0") != NULL);
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/*
 * test_no_hub: with no socket file (ENOENT), then a stale socket file
 * (ECONNREFUSED), every reading is dropped and logged, capture keeps
 * going, and no descriptor is left open.
 */
static void test_no_hub(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    FILE *log = tmpfile();
    const char *text;
    int with_log;   /* the baseline while the test's log is open */
    int lfd;
    uint32_t i;

    assert(log != NULL);
    with_log = open_fd_count();
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    for (i = 1; i <= 2; i++) {
        capture_sample s = light_sample(i);

        assert(capture_socket_emit_sample(&cs, &s) == 0);
        check_counts(&cs, i, 0, i);
        assert(cs.fd == -1 && open_fd_count() == with_log);
    }
    text = log_text(log);
    assert(count_text(text, " event=hub_drop ") == 2);
    assert(strstr(text, " source_sequence=1 reason=connect_failed "
                        "attempt=initial op=connect errno=2 ") != NULL);
    assert(strstr(text, " source_sequence=2 reason=connect_failed ") !=
           NULL);

    /* A socket file nobody listens on: ECONNREFUSED. */
    lfd = listen_at(1);
    assert(close(lfd) == 0);
    {
        capture_sample s = light_sample(3);
        char want[64];

        assert(capture_socket_emit_sample(&cs, &s) == 0);
        check_counts(&cs, 3, 0, 3);
        (void)snprintf(want, sizeof want, "op=connect errno=%d ",
                       ECONNREFUSED);
        assert(strstr(log_text(log), want) != NULL);
    }
    assert(cs.counts.connect_failures == 3 && cs.counts.connects == 0);
    assert(open_fd_count() == with_log);
    assert(capture_socket_close(&cs) == 0);
    assert(strstr(log_text(log), " reason=close sampled=3 "
                                 "socket_accepted=0 dropped=3") != NULL);
    assert(unlink(sock_path) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/*
 * test_socket_full: a hub that never reads. With the smallest send buffer
 * the queue fills; later readings are dropped with socket_full, the
 * connection is kept, and what was queued arrives intact, in order, with
 * the gaps that the drops left.
 */
static void test_socket_full(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    storage_record got[MAX_RECORDS];
    FILE *log = tmpfile();
    const char *text;
    size_t n;
    size_t k;
    int lfd;
    int cfd;
    uint32_t i;
    const uint32_t total = 60;

    assert(log != NULL);
    lfd = listen_at(4);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 1) == 0);
    for (i = 1; i <= total; i++) {
        capture_sample s = light_sample(i);

        assert(capture_socket_emit_sample(&cs, &s) == 0);
        assert(cs.counts.sampled == cs.counts.socket_accepted +
                                    cs.counts.dropped);
    }
    assert(cs.counts.sampled == total);
    assert(cs.counts.socket_accepted > 0 && cs.counts.dropped > 0);
    assert(cs.counts.connects == 1);   /* the connection was kept */
    text = log_text(log);
    assert(count_text(text, " event=hub_drop ") == cs.counts.dropped);
    assert(count_text(text, " reason=socket_full ") == cs.counts.dropped);
    assert(strstr(text, " sndbuf_requested=1 sndbuf_actual=") != NULL);

    cfd = accept_one(lfd);
    n = receive(cfd, got, MAX_RECORDS);
    assert(n == cs.counts.socket_accepted);
    for (k = 1; k < n; k++) {
        assert(got[k].source_sequence > got[k - 1].source_sequence);
    }
    printf("socket_full on this machine: SO_SNDBUF requested 1, %" PRIu64
           " of %u readings socket-accepted before EAGAIN (a measurement, "
           "not a limit)\n", cs.counts.socket_accepted, total);

    assert(capture_socket_close(&cs) == 0);
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/*
 * test_hub_restart: the hub goes away and a new one listens on the same
 * path. The next send fails with EPIPE (nothing queued), so the sink
 * reconnects once and resends that reading once, and the new hub
 * receives it exactly once (a sender-side check only).
 * Then, with no hub at all, the one reconnect fails and the reading is
 * dropped with no further attempt.
 */
static void test_hub_restart(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    storage_record got[MAX_RECORDS];
    FILE *log = tmpfile();
    capture_sample s;
    const char *text;
    int lfd;
    int cfd;

    assert(log != NULL);
    lfd = listen_at(4);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    s = light_sample(1);
    assert(capture_socket_emit_sample(&cs, &s) == 0);
    cfd = accept_one(lfd);
    assert(receive(cfd, got, MAX_RECORDS) == 1);

    /* The hub stops; a new one starts on the same path. */
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    lfd = listen_at(4);
    s = light_sample(2);
    assert(capture_socket_emit_sample(&cs, &s) == 0);
    check_counts(&cs, 2, 2, 0);
    assert(cs.counts.connects == 2 && cs.counts.resends == 1);
    cfd = accept_one(lfd);
    assert(receive(cfd, got, MAX_RECORDS) == 1);
    assert(got[0].source_sequence == 2);
    text = log_text(log);
    assert(strstr(text, " event=hub_disconnect ") != NULL);
    assert(strstr(text, " reason=send_failed op=send errno=") != NULL);
    assert(strstr(text, " attempt=reconnect sndbuf_requested=0 ") != NULL);

    /* The hub stops for good: the one reconnect fails; reading dropped. */
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    s = light_sample(3);
    assert(capture_socket_emit_sample(&cs, &s) == 0);
    check_counts(&cs, 3, 2, 1);
    assert(cs.counts.resends == 2 && cs.counts.connects == 2);
    assert(cs.counts.connect_failures == 1);
    assert(strstr(log_text(log), " source_sequence=3 reason=connect_failed "
                                 "attempt=reconnect op=connect errno=2 ") !=
           NULL);
    assert(cs.fd == -1);
    assert(capture_socket_close(&cs) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

#ifdef __linux__
/*
 * test_connect_backlog_full (Linux): a non-blocking AF_UNIX connect to a
 * listener whose backlog is full fails with EAGAIN at once. The sink
 * treats it as connect_incomplete, closes that descriptor, never sends on
 * it, and does not wait.
 */
static void test_connect_backlog_full(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    struct sockaddr_un a;
    FILE *log = tmpfile();
    int fill[64];
    size_t nfill = 0;
    int during;
    int lfd;
    size_t i;
    capture_sample s;
    char want[96];

    assert(log != NULL);
    lfd = listen_at(0);
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, sock_path, strlen(sock_path) + 1);
    /* Fill the backlog with connections nobody accepts. */
    for (;;) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        int fl;

        assert(fd >= 0 && nfill < COUNT_OF(fill));
        fl = fcntl(fd, F_GETFL);
        assert(fl != -1 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0);
        if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
            assert(errno == EAGAIN);
            assert(close(fd) == 0);
            break;
        }
        fill[nfill++] = fd;
    }
    assert(nfill > 0);
    during = open_fd_count();
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    s = light_sample(1);
    assert(capture_socket_emit_sample(&cs, &s) == 0);
    check_counts(&cs, 1, 0, 1);
    assert(cs.fd == -1 && open_fd_count() == during);
    (void)snprintf(want, sizeof want, " reason=connect_incomplete "
                   "attempt=initial op=connect errno=%d ", EAGAIN);
    assert(strstr(log_text(log), want) != NULL);
    assert(capture_socket_close(&cs) == 0);
    for (i = 0; i < nfill; i++) {
        assert(close(fill[i]) == 0);
    }
    assert(close(lfd) == 0 && unlink(sock_path) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}
#endif

/*
 * test_send_before_log: the text log fails. The reading is still sent
 * (send comes before the sample line), the emission returns EIO (fatal
 * for capture_run), the counters still balance, and close repeats the
 * counters on the error stream and returns EIO.
 */
static void test_send_before_log(void)
{
    int before = open_fd_count();
    capture_config cfg = light_cfg();
    clock_fake clk = {SEC, 0};
    capture_env env = fake_env(&clk);
    capture_socket cs;
    storage_record got[MAX_RECORDS];
    FILE *log = tmpfile();
    FILE *err = tmpfile();
    FILE *bad;
    capture_sample s;
    int lfd;
    int cfd;

    assert(log != NULL && err != NULL);
    lfd = listen_at(4);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    cs.err = err;
    bad = bad_log();
    cs.log = bad;
    s = light_sample(1);
    assert(capture_socket_emit_sample(&cs, &s) == EIO);
    check_counts(&cs, 1, 1, 0);
    cfd = accept_one(lfd);
    assert(receive(cfd, got, MAX_RECORDS) == 1);
    assert(got[0].source_sequence == 1);

    /* A drop with a failed log: still counted before the log write. */
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    s = light_sample(2);
    assert(capture_socket_emit_sample(&cs, &s) == EIO);
    check_counts(&cs, 2, 1, 1);

    assert(capture_socket_close(&cs) == EIO);
    assert(strstr(log_text(err), "SIMULATED sensor=light event=hub_counts "
                                 "transport=hub-socket") != NULL);
    assert(strstr(log_text(err), " reason=close sampled=2 "
                                 "socket_accepted=1 dropped=1") != NULL);
    assert(fclose(bad) == 0 && fclose(err) == 0 && fclose(log) == 0);
    assert(open_fd_count() == before);
}

/* ---- injected failures: a scripted syscall table ---- */

#define SCRIPT_CAP 8
#define FAKE_FD_BASE 900

typedef struct {
    int socket_errno;                 /* nonzero: socket() fails */
    int flags_errno;                  /* nonzero: set_flags fails */
    int setsockopt_errno;
    int getsockopt_errno;
    int close_errno;                  /* nonzero: close() fails (fd freed) */
    int connect_errno[SCRIPT_CAP];    /* by call; 0: connected */
    ssize_t send_result[SCRIPT_CAP];  /* by call; -1 uses send_errno */
    int send_errno[SCRIPT_CAP];
    unsigned send_scripted;           /* calls past this send 48 bytes */
    unsigned sockets;
    unsigned connects;
    unsigned sends;
    unsigned closes;
    int send_fd[SCRIPT_CAP];
    int open_fake[SCRIPT_CAP];        /* 1 while that fake fd is open */
    int sndbuf_set;
    FILE *watch_log;                  /* non-NULL: record the log at send */
    unsigned sample_lines_at_send[SCRIPT_CAP];
} fake_sys_state;

static fake_sys_state fs;

/* fake_socket: a new fake descriptor, or the scripted failure. */
static int fake_socket(int domain, int type, int protocol)
{
    assert(domain == AF_UNIX && type == SOCK_STREAM && protocol == 0);
    if (fs.socket_errno != 0) {
        errno = fs.socket_errno;
        return -1;
    }
    assert(fs.sockets < SCRIPT_CAP);
    fs.open_fake[fs.sockets] = 1;
    return FAKE_FD_BASE + (int)fs.sockets++;
}

/* fake_set_flags: 0, or the scripted failure. */
static int fake_set_flags(int fd)
{
    assert(fd >= FAKE_FD_BASE && fs.open_fake[fd - FAKE_FD_BASE]);
    if (fs.flags_errno != 0) {
        errno = fs.flags_errno;
        return -1;
    }
    return 0;
}

/* fake_setsockopt: records SO_SNDBUF, or the scripted failure. */
static int fake_setsockopt(int fd, int level, int name, const void *value,
                           socklen_t len)
{
    (void)fd;
    assert(level == SOL_SOCKET && name == SO_SNDBUF &&
           len == sizeof(int));
    if (fs.setsockopt_errno != 0) {
        errno = fs.setsockopt_errno;
        return -1;
    }
    memcpy(&fs.sndbuf_set, value, sizeof fs.sndbuf_set);
    return 0;
}

/* fake_getsockopt: twice the request (as Linux does), or a failure. */
static int fake_getsockopt(int fd, int level, int name, void *value,
                           socklen_t *len)
{
    int v = fs.sndbuf_set != 0 ? 2 * fs.sndbuf_set : 212992;

    (void)fd;
    assert(level == SOL_SOCKET && name == SO_SNDBUF &&
           *len == sizeof(int));
    if (fs.getsockopt_errno != 0) {
        errno = fs.getsockopt_errno;
        return -1;
    }
    memcpy(value, &v, sizeof v);
    return 0;
}

/* fake_connect: the scripted result for this call. */
static int fake_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    int e;

    (void)addr;
    (void)len;
    assert(fd >= FAKE_FD_BASE && fs.open_fake[fd - FAKE_FD_BASE]);
    assert(fs.connects < SCRIPT_CAP);
    e = fs.connect_errno[fs.connects++];
    if (e != 0) {
        errno = e;
        return -1;
    }
    return 0;
}

/* fake_send: the scripted result for this call, else all 48 bytes. */
static ssize_t fake_send(int fd, const void *buf, size_t len, int flags)
{
    unsigned i = fs.sends++;

    (void)buf;
    (void)flags;
    assert(len == WIRE_MESSAGE_SIZE_BYTES);
    assert(fd >= FAKE_FD_BASE && fs.open_fake[fd - FAKE_FD_BASE]);
    assert(i < SCRIPT_CAP);
    fs.send_fd[i] = fd;
    if (fs.watch_log != NULL) {
        fs.sample_lines_at_send[i] =
            count_text(log_text(fs.watch_log), " event=sample ");
    }
    if (i >= fs.send_scripted) {
        return (ssize_t)len;
    }
    if (fs.send_result[i] < 0) {
        errno = fs.send_errno[i];
        return -1;
    }
    return fs.send_result[i];
}

/* fake_close: frees the fake fd, then fails if scripted (as Linux does). */
static int fake_close(int fd)
{
    assert(fd >= FAKE_FD_BASE && fs.open_fake[fd - FAKE_FD_BASE]);
    fs.open_fake[fd - FAKE_FD_BASE] = 0;
    fs.closes++;
    if (fs.close_errno != 0) {
        errno = fs.close_errno;
        return -1;
    }
    return 0;
}

static const capture_socket_sys fake_sys = {
    fake_socket, fake_set_flags, fake_setsockopt, fake_getsockopt,
    fake_connect, fake_send, fake_close
};

/* fake_open_count: fake descriptors still open. */
static unsigned fake_open_count(void)
{
    unsigned n = 0;
    unsigned i;

    for (i = 0; i < SCRIPT_CAP; i++) {
        n += fs.open_fake[i] != 0;
    }
    return n;
}

typedef struct {
    capture_socket cs;
    clock_fake clk;
    capture_env env;
    FILE *log;
} rig;

/* rig_open: a fresh fake table, log and sink. */
static void rig_open(rig *r, int sndbuf_request_bytes)
{
    capture_config cfg = light_cfg();

    memset(&fs, 0, sizeof fs);
    r->clk.now_ns = SEC;
    r->clk.clock_errno = 0;
    r->env = fake_env(&r->clk);
    r->log = tmpfile();
    assert(r->log != NULL);
    assert(capture_socket_open_sys(&r->cs, r->log, sock_path, &cfg, &r->env,
                                   sndbuf_request_bytes, &fake_sys) == 0);
}

/* rig_emit: one emission of source sequence seq; returns its result. */
static int rig_emit(rig *r, uint32_t seq)
{
    capture_sample s = light_sample(seq);

    return capture_socket_emit_sample(&r->cs, &s);
}

/* rig_close: close the sink and the log; no fake fd may stay open. */
static int rig_close(rig *r)
{
    int e = capture_socket_close(&r->cs);

    assert(fclose(r->log) == 0);
    assert(fake_open_count() == 0);
    return e;
}

/*
 * test_connect_incomplete: EINPROGRESS, EALREADY, EAGAIN and EINTR from a
 * non-blocking connect all close that descriptor at once, never send on
 * it, drop the reading, and leave the next reading to try a fresh
 * connection (one attempt per reading, no loop).
 */
static void test_connect_incomplete(void)
{
    static const int codes[] = {EINPROGRESS, EALREADY, EAGAIN, EINTR};
    size_t i;

    for (i = 0; i < COUNT_OF(codes); i++) {
        rig r;
        char want[96];

        rig_open(&r, 0);
        fs.connect_errno[0] = codes[i];
        assert(rig_emit(&r, 1) == 0);
        assert(fs.sockets == 1 && fs.connects == 1 && fs.sends == 0);
        assert(fs.closes == 1 && fake_open_count() == 0 && r.cs.fd == -1);
        check_counts(&r.cs, 1, 0, 1);
        assert(r.cs.counts.connect_failures == 1);
        (void)snprintf(want, sizeof want, " source_sequence=1 "
                       "reason=connect_incomplete attempt=initial "
                       "op=connect errno=%d ", codes[i]);
        assert(strstr(log_text(r.log), want) != NULL);

        /* The next reading: one fresh attempt, which now succeeds. */
        assert(rig_emit(&r, 2) == 0);
        assert(fs.sockets == 2 && fs.connects == 2 && fs.sends == 1);
        assert(fs.send_fd[0] == FAKE_FD_BASE + 1);
        check_counts(&r.cs, 2, 1, 1);
        assert(rig_close(&r) == 0);
    }
}

/* test_connect_setup_failures: socket() and flag failures drop cleanly. */
static void test_connect_setup_failures(void)
{
    rig r;

    rig_open(&r, 0);
    fs.socket_errno = EMFILE;
    assert(rig_emit(&r, 1) == 0);
    assert(fs.connects == 0 && fs.sends == 0);
    check_counts(&r.cs, 1, 0, 1);
    assert(strstr(log_text(r.log), " reason=connect_failed attempt=initial "
                                   "op=socket errno=24 ") != NULL);
    assert(rig_close(&r) == 0);

    rig_open(&r, 0);
    fs.flags_errno = EBADF;
    assert(rig_emit(&r, 1) == 0);
    assert(fs.connects == 0 && fs.sends == 0 && fs.closes == 1);
    check_counts(&r.cs, 1, 0, 1);
    assert(strstr(log_text(r.log), " op=set_flags errno=9 ") != NULL);
    assert(rig_close(&r) == 0);
}

/*
 * test_sndbuf: the request is set before connect and logged with the
 * actual size; a failed setsockopt or getsockopt is logged, not fatal.
 */
static void test_sndbuf(void)
{
    rig r;
    const char *text;

    rig_open(&r, CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES);
    assert(rig_emit(&r, 1) == 0);
    assert(fs.sndbuf_set == CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES);
    assert(strstr(log_text(r.log), " sndbuf_requested=4096 "
                                   "sndbuf_actual=8192") != NULL);
    assert(rig_close(&r) == 0);

    rig_open(&r, CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES);
    fs.setsockopt_errno = EINVAL;
    fs.getsockopt_errno = EBADF;
    assert(rig_emit(&r, 1) == 0);
    check_counts(&r.cs, 1, 1, 0);
    text = log_text(r.log);
    assert(strstr(text, " sndbuf_requested=4096 sndbuf_set_errno=22 "
                        "sndbuf_actual=none sndbuf_errno=9") != NULL);
    assert(rig_close(&r) == 0);

    /* No request: setsockopt is not called; the default is logged. */
    rig_open(&r, 0);
    assert(rig_emit(&r, 1) == 0);
    assert(fs.sndbuf_set == 0);
    assert(strstr(log_text(r.log), " sndbuf_requested=0 "
                                   "sndbuf_actual=212992") != NULL);
    assert(rig_close(&r) == 0);
}

/*
 * test_send_results: each send() outcome and what happens to the
 * connection. Only EPIPE/ECONNRESET/ENOTCONN reconnect, once.
 */
static void test_send_results(void)
{
    static const int reconnect_codes[] = {EPIPE, ECONNRESET, ENOTCONN};
    rig r;
    size_t i;

    /* Partial send: closed, dropped, never resent; next reading
     * reconnects. */
    rig_open(&r, 0);
    fs.send_scripted = 1;
    fs.send_result[0] = 20;
    assert(rig_emit(&r, 1) == 0);
    assert(fs.sends == 1 && fs.closes == 1 && r.cs.fd == -1);
    check_counts(&r.cs, 1, 0, 1);
    assert(strstr(log_text(r.log), " source_sequence=1 reason=partial_send "
                                   "attempt=initial op=send errno=0 "
                                   "sent_bytes=20") != NULL);
    assert(rig_emit(&r, 2) == 0);
    assert(fs.connects == 2 && fs.sends == 2);
    check_counts(&r.cs, 2, 1, 1);
    assert(rig_close(&r) == 0);

    /* EAGAIN (socket full) and EINTR: dropped, connection kept. */
    rig_open(&r, 0);
    fs.send_scripted = 2;
    fs.send_result[0] = -1;
    fs.send_errno[0] = EAGAIN;
    fs.send_result[1] = -1;
    fs.send_errno[1] = EINTR;
    assert(rig_emit(&r, 1) == 0);
    assert(rig_emit(&r, 2) == 0);
    assert(rig_emit(&r, 3) == 0);
    assert(fs.connects == 1 && fs.closes == 0 && fs.sends == 3);
    assert(fs.send_fd[0] == fs.send_fd[2]);
    check_counts(&r.cs, 3, 1, 2);
    assert(strstr(log_text(r.log), " source_sequence=1 reason=socket_full ")
           != NULL);
    assert(strstr(log_text(r.log), " source_sequence=2 "
                                   "reason=send_interrupted ") != NULL);
    assert(rig_close(&r) == 0);

    /* Another send error: closed and dropped, no reconnect. */
    rig_open(&r, 0);
    fs.send_scripted = 1;
    fs.send_result[0] = -1;
    fs.send_errno[0] = EIO;
    assert(rig_emit(&r, 1) == 0);
    assert(fs.connects == 1 && fs.sends == 1 && fs.closes == 1);
    check_counts(&r.cs, 1, 0, 1);
    assert(r.cs.counts.resends == 0);
    assert(strstr(log_text(r.log), " reason=send_failed attempt=initial "
                                   "op=send errno=5 ") != NULL);
    assert(rig_close(&r) == 0);

    for (i = 0; i < COUNT_OF(reconnect_codes); i++) {
        /* Reconnect and resend once: accepted on the new connection. */
        rig_open(&r, 0);
        fs.send_scripted = 1;
        fs.send_result[0] = -1;
        fs.send_errno[0] = reconnect_codes[i];
        assert(rig_emit(&r, 1) == 0);
        assert(fs.connects == 2 && fs.sends == 2 && fs.closes == 1);
        assert(fs.send_fd[0] != fs.send_fd[1]);
        check_counts(&r.cs, 1, 1, 0);
        assert(r.cs.counts.resends == 1 && r.cs.counts.connects == 2);
        assert(rig_close(&r) == 0);

        /* The resend fails the same way: dropped, and nothing more. */
        rig_open(&r, 0);
        fs.send_scripted = 2;
        fs.send_result[0] = -1;
        fs.send_errno[0] = reconnect_codes[i];
        fs.send_result[1] = -1;
        fs.send_errno[1] = reconnect_codes[i];
        assert(rig_emit(&r, 1) == 0);
        assert(fs.connects == 2 && fs.sends == 2 && fs.closes == 2);
        check_counts(&r.cs, 1, 0, 1);
        assert(strstr(log_text(r.log), " reason=disconnected "
                                       "attempt=reconnect op=send ") != NULL);
        assert(rig_close(&r) == 0);

        /* The reconnect is incomplete: closed, dropped, no resend. */
        rig_open(&r, 0);
        fs.send_scripted = 1;
        fs.send_result[0] = -1;
        fs.send_errno[0] = reconnect_codes[i];
        fs.connect_errno[1] = EINPROGRESS;
        assert(rig_emit(&r, 1) == 0);
        assert(fs.connects == 2 && fs.sends == 1 && fs.closes == 2);
        check_counts(&r.cs, 1, 0, 1);
        assert(strstr(log_text(r.log), " reason=connect_incomplete "
                                       "attempt=reconnect ") != NULL);
        assert(rig_close(&r) == 0);
    }
}

/*
 * test_close_failures: a failed close() during a disconnect is logged and
 * not fatal; a failed close() at shutdown is returned.
 */
static void test_close_failures(void)
{
    rig r;

    rig_open(&r, 0);
    fs.send_scripted = 1;
    fs.send_result[0] = -1;
    fs.send_errno[0] = EIO;
    fs.close_errno = EIO;
    assert(rig_emit(&r, 1) == 0);
    assert(r.cs.fd == -1);
    assert(strstr(log_text(r.log), " close_errno=5") != NULL);
    fs.close_errno = 0;
    assert(rig_close(&r) == 0);

    rig_open(&r, 0);
    assert(rig_emit(&r, 1) == 0);
    fs.close_errno = EIO;
    assert(capture_socket_close(&r.cs) == EIO);
    assert(strstr(log_text(r.log), " reason=shutdown close_errno=5") !=
           NULL);
    assert(fclose(r.log) == 0);
    assert(fake_open_count() == 0);
}

/*
 * test_send_order: the agreed order (design M2). When each send happens,
 * the reading's sample line has not been written yet, for an accepted
 * reading and for a reconnect-and-resend; the line follows afterwards.
 */
static void test_send_order(void)
{
    rig r;

    rig_open(&r, 0);
    fs.watch_log = r.log;
    assert(rig_emit(&r, 1) == 0);
    assert(fs.sends == 1 && fs.sample_lines_at_send[0] == 0);
    assert(count_text(log_text(r.log), " event=sample ") == 1);

    fs.send_scripted = 2;   /* call 1 (the second send) fails with EPIPE */
    fs.send_result[1] = -1;
    fs.send_errno[1] = EPIPE;
    assert(rig_emit(&r, 2) == 0);
    assert(fs.sends == 3);
    assert(fs.sample_lines_at_send[1] == 1 && fs.sample_lines_at_send[2] == 1);
    assert(count_text(log_text(r.log), " event=sample ") == 2);
    check_counts(&r.cs, 2, 2, 0);
    fs.watch_log = NULL;
    assert(rig_close(&r) == 0);
}

/* test_clock_failure: lines say mono_ns=none and the errno; still sent. */
static void test_clock_failure(void)
{
    rig r;
    const char *text;

    rig_open(&r, 0);
    r.clk.clock_errno = EINVAL;
    assert(rig_emit(&r, 1) == 0);
    check_counts(&r.cs, 1, 1, 0);
    text = log_text(r.log);
    assert(strstr(text, " event=hub_connect transport=hub-socket "
                        "mono_ns=none ") != NULL);
    assert(strstr(text, " mono_errno=22\n") != NULL);
    assert(rig_close(&r) == 0);
}

/* ---- capture_run with mocked capture input ---- */

static const uint8_t cmd_power_on[] = {0x01};
static const uint8_t cmd_mtreg_high[] = {0x42};
static const uint8_t cmd_mtreg_low[] = {0x65};
static const uint8_t cmd_one_time_h[] = {0x20};
static const uint8_t light_raw_12[] = {0x00, 0x0c};  /* 12 counts: 10000 mlx */

typedef struct {
    i2c_mock_step steps[MAX_STEPS];
    size_t step_count;
    i2c_mock mock;
    clock_fake clk;
    unsigned heartbeats;
    unsigned stop_after_heartbeats;
    capture_socket *cs;
} world;

/* add: one scripted mock step. */
static void add(world *w, i2c_mock_op op, const uint8_t *bytes, size_t len,
                uint32_t min_wait_us)
{
    i2c_mock_step step = {op, bytes, len, len, 0, min_wait_us};

    assert(w->step_count < MAX_STEPS);
    w->steps[w->step_count++] = step;
}

/* script_light: init, then n measurements of 12 counts. */
static void script_light(world *w, unsigned n)
{
    add(w, I2C_MOCK_WRITE, cmd_power_on, 1, 0);
    add(w, I2C_MOCK_WRITE, cmd_mtreg_high, 1, 0);
    add(w, I2C_MOCK_WRITE, cmd_mtreg_low, 1, 0);
    while (n-- > 0) {
        add(w, I2C_MOCK_WRITE, cmd_one_time_h, 1, 0);
        add(w, I2C_MOCK_WAIT, NULL, 0, 180000);
        add(w, I2C_MOCK_READ, light_raw_12, 2, 0);
    }
}

/* w_open: open the scripted mock (always SIMULATED). */
static i2c_result w_open(void *ctx, i2c_device *dev, unsigned bus_number,
                         uint8_t address_7bit, int *cleanup_errno)
{
    world *w = ctx;
    i2c_result r = {I2C_STATUS_OK, 0, 0, 0};

    (void)bus_number;
    *cleanup_errno = 0;
    assert(i2c_mock_open(&w->mock, dev, address_7bit, w->steps,
                         w->step_count) == I2C_STATUS_OK);
    return r;
}

/* w_clock: the world's fake clock. */
static int w_clock(void *ctx, capture_clock clock, struct timespec *out)
{
    world *w = ctx;

    return clk_read(&w->clk, clock, out);
}

/* w_sleep: jump the fake clock to the deadline. */
static int w_sleep(void *ctx, int64_t deadline_mono_ns)
{
    world *w = ctx;

    if (deadline_mono_ns > w->clk.now_ns) {
        w->clk.now_ns = deadline_mono_ns;
    }
    return 0;
}

/* w_trust: untrusted, as on the Pi with no network. */
static capture_clock_trust w_trust(void *ctx, int *err)
{
    (void)ctx;
    *err = 0;
    return CAPTURE_CLOCK_UNTRUSTED;
}

/* w_stop: after the configured number of heartbeats. */
static int w_stop(void *ctx)
{
    world *w = ctx;

    return w->heartbeats >= w->stop_after_heartbeats;
}

/* w_heartbeat: the sink's heartbeat, plus a count for w_stop. */
static int w_heartbeat(void *ctx, const capture_heartbeat *h)
{
    world *w = ctx;

    w->heartbeats++;
    return capture_socket_emit_heartbeat(w->cs, h);
}

/* w_sample: the sink's sample callback. */
static int w_sample(void *ctx, const capture_sample *s)
{
    world *w = ctx;

    return capture_socket_emit_sample(w->cs, s);
}

/* world_env: the capture_env over the world. */
static capture_env world_env(world *w)
{
    capture_env env;

    memset(&env, 0, sizeof env);
    env.open_device = w_open;
    env.read_clock = w_clock;
    env.sleep_until = w_sleep;
    env.check_clock_trust = w_trust;
    env.stop_requested = w_stop;
    env.ctx = w;
    env.is_simulated = 1;
    return env;
}

/*
 * test_capture_run: capture_run (unchanged) drives the sink with a
 * scripted light sensor. Every reading reaches a real listener and passes
 * the hub's checks, heartbeats and a 60 s counters line are logged, and
 * the counters balance.
 */
static void test_capture_run(void)
{
    int before = open_fd_count();
    static world w;
    static capture_socket cs;
    capture_config cfg = light_cfg();
    capture_env env;
    capture_sink sink;
    capture_outcome out;
    storage_record got[MAX_RECORDS];
    FILE *log = tmpfile();
    const char *text;
    int lfd;
    int cfd;
    size_t n;
    size_t i;

    assert(log != NULL);
    memset(&w, 0, sizeof w);
    w.clk.now_ns = 5 * SEC;
    /* Light reads on every tick: 8 heartbeats, 8 readings, over 70 s. */
    w.stop_after_heartbeats = 8;
    script_light(&w, 8);
    w.cs = &cs;
    env = world_env(&w);
    lfd = listen_at(4);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env,
                               CAPTURE_SOCKET_SNDBUF_REQUEST_BYTES) == 0);
    sink.emit_sample = w_sample;
    sink.emit_heartbeat = w_heartbeat;
    sink.ctx = &w;
    assert(capture_run(&cfg, &env, &sink, &out) == CAPTURE_EXIT_STOPPED);
    check_counts(&cs, 8, 8, 0);

    cfd = accept_one(lfd);
    n = receive(cfd, got, MAX_RECORDS);
    assert(n == 8);
    for (i = 0; i < n; i++) {
        assert(got[i].source_sequence == i + 1);
        assert(got[i].record_type == STORAGE_RECORD_TYPE_LIGHT);
        assert(got[i].flags & STORAGE_FLAG_VALID);
        assert(got[i].flags & STORAGE_FLAG_CLOCK_UNTRUSTED);
        assert(got[i].sensor_value == 10000 && got[i].monotonic_ns != 0);
    }
    text = log_text(log);
    assert(count_text(text, "SIMULATED sensor=light event=heartbeat ") == 8);
    assert(count_text(text, " event=sample ") == 8);
    assert(count_text(text, " reason=periodic ") >= 1);
    assert(capture_socket_close(&cs) == 0);
    assert(strstr(log_text(log), " reason=close sampled=8 socket_accepted=8 "
                                 "dropped=0") != NULL);
    assert(close(cfd) == 0 && close(lfd) == 0);
    assert(unlink(sock_path) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/*
 * test_capture_run_no_hub: with no hub, every reading is dropped and
 * logged, and capture_run still runs to a clean stop: a failed send is
 * never fatal.
 */
static void test_capture_run_no_hub(void)
{
    int before = open_fd_count();
    static world w;
    static capture_socket cs;
    capture_config cfg = light_cfg();
    capture_env env;
    capture_sink sink;
    capture_outcome out;
    FILE *log = tmpfile();

    assert(log != NULL);
    memset(&w, 0, sizeof w);
    w.clk.now_ns = 5 * SEC;
    w.stop_after_heartbeats = 4;
    script_light(&w, 4);
    w.cs = &cs;
    env = world_env(&w);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    sink.emit_sample = w_sample;
    sink.emit_heartbeat = w_heartbeat;
    sink.ctx = &w;
    assert(capture_run(&cfg, &env, &sink, &out) == CAPTURE_EXIT_STOPPED);
    check_counts(&cs, 4, 0, 4);
    assert(count_text(log_text(log), " event=hub_drop ") == 4);
    assert(capture_socket_close(&cs) == 0);
    assert(fclose(log) == 0);
    assert(open_fd_count() == before);
}

/*
 * test_capture_run_log_failure: a text log failure stops capture_run with
 * SINK_FAILED (the startup heartbeat line is the first write).
 */
static void test_capture_run_log_failure(void)
{
    int before = open_fd_count();
    static world w;
    static capture_socket cs;
    capture_config cfg = light_cfg();
    capture_env env;
    capture_sink sink;
    capture_outcome out;
    FILE *log = tmpfile();
    FILE *err = tmpfile();
    FILE *bad;

    assert(log != NULL && err != NULL);
    memset(&w, 0, sizeof w);
    w.clk.now_ns = 5 * SEC;
    w.stop_after_heartbeats = 4;
    script_light(&w, 3);
    w.cs = &cs;
    env = world_env(&w);
    assert(capture_socket_open(&cs, log, sock_path, &cfg, &env, 0) == 0);
    cs.err = err;
    bad = bad_log();
    cs.log = bad;
    sink.emit_sample = w_sample;
    sink.emit_heartbeat = w_heartbeat;
    sink.ctx = &w;
    assert(capture_run(&cfg, &env, &sink, &out) ==
           CAPTURE_EXIT_SINK_FAILED);
    assert(out.exit_errno == EIO);
    check_counts(&cs, 0, 0, 0);
    assert(capture_socket_close(&cs) == EIO);
    assert(strstr(log_text(err), " reason=close sampled=0 ") != NULL);
    assert(fclose(bad) == 0 && fclose(err) == 0 && fclose(log) == 0);
    assert(open_fd_count() == before);
}

/* main: run every test in a fresh temporary folder. */
int main(void)
{
    make_temp_dir();
    test_open();
    test_send_received();
    test_no_hub();
    test_socket_full();
    test_hub_restart();
#ifdef __linux__
    test_connect_backlog_full();
#endif
    test_send_before_log();
    test_connect_incomplete();
    test_connect_setup_failures();
    test_sndbuf();
    test_send_results();
    test_close_failures();
    test_send_order();
    test_clock_failure();
    test_capture_run();
    test_capture_run_no_hub();
    test_capture_run_log_failure();
    remove_temp();
    printf("SIMULATED capture socket tests passed (hand-built and "
           "scripted-mock samples, fake clock; real Unix-domain sockets in "
           "a temporary folder and a scripted syscall table; no sensor, "
           "/dev/i2c device or hub process used)\n");
    return 0;
}
