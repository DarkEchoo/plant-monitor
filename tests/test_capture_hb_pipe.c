#define _POSIX_C_SOURCE 200809L

#include "capture_hb_pipe.h"
#include "ipc/heartbeat.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * Tests of the capture heartbeat sender (capture_hb_pipe.h, contract v1).
 * Hand-built capture_heartbeat values, a fake clock, a recording inner
 * sink, and either a scripted write seam or a real pipe. No sensor,
 * /dev/i2c device, supervisor or hub is used.
 */

#define SEC INT64_C(1000000000)

/* The fake world: clock, inner sink and scripted writes. */
typedef struct {
    int64_t now_ns;
    int clock_errno;
    unsigned inner_heartbeats;
    unsigned inner_samples;
    int inner_errno;
    unsigned writes_at_inner;     /* writes seen when inner last ran */
    /* scripted write results, in order; then success */
    int script_errno[8];          /* 0: write everything */
    ssize_t script_len[8];        /* used when errno is 0 and len >= 0;
                                     -2: fail with errno left at 0 */
    unsigned script_n;
    unsigned writes;
    uint8_t last[HEARTBEAT_MESSAGE_BYTES];
} world;

/* fake_read_clock: the world's monotonic time, or its error. */
static int fake_read_clock(void *ctx, capture_clock clock,
                           struct timespec *out)
{
    world *w = ctx;

    (void)clock;
    if (w->clock_errno != 0) {
        return w->clock_errno;
    }
    out->tv_sec = (time_t)(w->now_ns / SEC);
    out->tv_nsec = (long)(w->now_ns % SEC);
    return 0;
}

/* inner_heartbeat / inner_sample: the wrapped sink, recording calls. */
static int inner_heartbeat(void *ctx, const capture_heartbeat *h)
{
    world *w = ctx;

    (void)h;
    w->inner_heartbeats++;
    w->writes_at_inner = w->writes;
    return w->inner_errno;
}

/* inner_sample: the inner sink's sample callback; counts, always OK. */
static int inner_sample(void *ctx, const capture_sample *s)
{
    world *w = ctx;

    (void)s;
    w->inner_samples++;
    return 0;
}

/* scripted_write: the next scripted result; then a whole write. */
static ssize_t scripted_write(void *ctx, int fd, const void *buf, size_t len)
{
    world *w = ctx;
    unsigned k = w->writes++;

    assert(fd == 7);
    assert(len == HEARTBEAT_MESSAGE_BYTES);
    if (k < w->script_n) {
        if (w->script_errno[k] != 0) {
            errno = w->script_errno[k];
            return -1;
        }
        if (w->script_len[k] >= 0) {
            return w->script_len[k];
        }
        if (w->script_len[k] == -2) {
            errno = 0;
            return -1;
        }
    }
    memcpy(w->last, buf, len);
    return (ssize_t)len;
}

/* setup: a wrapper over the world's inner sink, writing to "fd 7". */
static void setup(world *w, capture_env *env, capture_hb_pipe *hb,
                  capture_sensor sensor, FILE *log)
{
    capture_sink inner = {inner_sample, inner_heartbeat, NULL};

    memset(env, 0, sizeof *env);
    env->read_clock = fake_read_clock;
    env->ctx = w;
    inner.ctx = w;
    assert(capture_hb_pipe_init(hb, &inner, 7, sensor, env, log) == 0);
    capture_hb_pipe_set_write(hb, scripted_write, w);
}

/* beat: a capture heartbeat in state st. */
static capture_heartbeat beat(capture_sensor sensor, capture_state st,
                              uint64_t tick)
{
    capture_heartbeat h;

    memset(&h, 0, sizeof h);
    h.sensor = sensor;
    h.is_simulated = 1;
    h.state = st;
    h.tick = tick;
    return h;
}

/* log_text: everything written to log so far. */
static const char *log_text(FILE *log)
{
    static char text[4096];
    size_t n;

    assert(fflush(log) == 0);
    rewind(log);
    n = fread(text, 1, sizeof text - 1, log);
    text[n] = '\0';
    return text;
}

/* test_init_refuses: bad arguments leave *hb untouched. */
static void test_init_refuses(void)
{
    world w;
    capture_env env;
    capture_hb_pipe hb;
    capture_hb_pipe before;
    capture_sink inner = {inner_sample, inner_heartbeat, NULL};
    capture_sink no_beat = {inner_sample, NULL, NULL};

    memset(&w, 0, sizeof w);
    memset(&env, 0, sizeof env);
    memset(&hb, 0x5a, sizeof hb);
    before = hb;
    assert(capture_hb_pipe_init(&hb, &inner, -1, CAPTURE_SENSOR_LIGHT, &env,
                                stdout) == EINVAL);
    assert(capture_hb_pipe_init(&hb, &no_beat, 3, CAPTURE_SENSOR_LIGHT,
                                &env, stdout) == EINVAL);
    assert(capture_hb_pipe_init(&hb, &inner, 3, (capture_sensor)9, &env,
                                stdout) == EINVAL);
    assert(capture_hb_pipe_init(&hb, &inner, 3, CAPTURE_SENSOR_LIGHT, NULL,
                                stdout) == EINVAL);
    assert(capture_hb_pipe_init(&hb, &inner, 3, CAPTURE_SENSOR_LIGHT, &env,
                                NULL) == EINVAL);
    assert(capture_hb_pipe_init(NULL, &inner, 3, CAPTURE_SENSOR_LIGHT, &env,
                                stdout) == EINVAL);
    assert(memcmp(&hb, &before, sizeof hb) == 0);
}

/* test_message: inner first, then one valid message per heartbeat with
 * the process, the state mapping and the clock. Samples pass through. */
static void test_message(void)
{
    static const struct {
        capture_sensor sensor;
        capture_state state;
        unsigned process;
        unsigned wire_state;
    } cases[] = {
        {CAPTURE_SENSOR_LIGHT, CAPTURE_STATE_STARTING, 1, 0},
        {CAPTURE_SENSOR_LIGHT, CAPTURE_STATE_OK, 1, 0},
        {CAPTURE_SENSOR_LIGHT, CAPTURE_STATE_DEGRADED, 1, 1},
        {CAPTURE_SENSOR_SOIL, CAPTURE_STATE_STARTING, 2, 0},
        {CAPTURE_SENSOR_SOIL, CAPTURE_STATE_OK, 2, 0},
        {CAPTURE_SENSOR_SOIL, CAPTURE_STATE_DEGRADED, 2, 1},
    };
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        world w;
        capture_env env;
        capture_hb_pipe hb;
        capture_sink sink;
        capture_heartbeat h = beat(cases[i].sensor, cases[i].state, i);
        capture_sample s;
        heartbeat_message m;
        FILE *log = tmpfile();

        assert(log != NULL);
        memset(&w, 0, sizeof w);
        w.now_ns = 42 * SEC + 7;
        setup(&w, &env, &hb, cases[i].sensor, log);
        sink = capture_hb_pipe_sink(&hb);
        assert(sink.emit_heartbeat(sink.ctx, &h) == 0);
        assert(w.inner_heartbeats == 1 && w.writes_at_inner == 0);
        assert(w.writes == 1 && hb.sent == 1);
        assert(heartbeat_decode(w.last, cases[i].process, &m) ==
               HEARTBEAT_VALID);
        assert(m.state == cases[i].wire_state);
        assert(m.mono_ns == (uint64_t)(42 * SEC + 7));
        memset(&s, 0, sizeof s);
        assert(sink.emit_sample(sink.ctx, &s) == 0);
        assert(w.inner_samples == 1 && w.writes == 1);
        assert(log_text(log)[0] == '\0');      /* nothing to report */
        assert(fclose(log) == 0);
    }
}

/* test_inner_failure: the inner sink's error is returned; nothing sent. */
static void test_inner_failure(void)
{
    world w;
    capture_env env;
    capture_hb_pipe hb;
    capture_heartbeat h = beat(CAPTURE_SENSOR_LIGHT, CAPTURE_STATE_OK, 1);

    memset(&w, 0, sizeof w);
    w.inner_errno = EIO;
    setup(&w, &env, &hb, CAPTURE_SENSOR_LIGHT, stdout);
    assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == EIO);
    assert(w.writes == 0 && hb.sent == 0);
}

/* test_clock_failure: mono_ns 0 ("clock read failed"), still sent. */
static void test_clock_failure(void)
{
    world w;
    capture_env env;
    capture_hb_pipe hb;
    capture_heartbeat h = beat(CAPTURE_SENSOR_SOIL, CAPTURE_STATE_OK, 1);
    heartbeat_message m;

    memset(&w, 0, sizeof w);
    w.now_ns = 9 * SEC;
    w.clock_errno = EINVAL;
    setup(&w, &env, &hb, CAPTURE_SENSOR_SOIL, stdout);
    assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == 0);
    assert(heartbeat_decode(w.last, 2, &m) == HEARTBEAT_VALID);
    assert(m.mono_ns == 0 && hb.clock_failures == 1 && hb.sent == 1);
}

/* test_write_errors: EINTR retried; EAGAIN logged and skipped (0);
 * EPIPE, EIO and a short write logged and returned (capture exits 1).
 * Each line carries the heartbeat's monotonic time (mono_ns). */
static void test_write_errors(void)
{
    static const struct {
        int err;
        ssize_t len;
        int want;
        const char *event;
    } cases[] = {
        {EAGAIN, -1, 0, "event=heartbeat_pipe_full tick=3 "
                        "mono_ns=7000000001 fd=7 errno=11 "},
        {EPIPE, -1, EPIPE, "event=heartbeat_pipe_failed tick=3 "
                           "mono_ns=7000000001 fd=7 errno=32 "},
        {EIO, -1, EIO, "event=heartbeat_pipe_failed tick=3 "
                       "mono_ns=7000000001 fd=7 errno=5 "},
        {0, 9, EIO, "event=heartbeat_pipe_failed tick=3 "
                    "mono_ns=7000000001 fd=7 errno=5 "},
        {0, -2, EIO, "event=heartbeat_pipe_failed tick=3 "
                     "mono_ns=7000000001 fd=7 errno=5 "},
    };
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        world w;
        capture_env env;
        capture_hb_pipe hb;
        capture_heartbeat h = beat(CAPTURE_SENSOR_LIGHT,
                                   CAPTURE_STATE_DEGRADED, 3);
        FILE *log = tmpfile();
        const char *text;

        assert(log != NULL);
        memset(&w, 0, sizeof w);
        w.now_ns = 7 * SEC + 1;
        /* EINTR twice first: retried, never reported */
        w.script_errno[0] = EINTR;
        w.script_errno[1] = EINTR;
        w.script_errno[2] = cases[i].err;
        w.script_len[2] = cases[i].len;
        w.script_len[0] = w.script_len[1] = -1;
        w.script_n = 3;
        setup(&w, &env, &hb, CAPTURE_SENSOR_LIGHT, log);
        assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == cases[i].want);
        assert(w.writes == 3 && hb.sent == 0);
        assert(hb.skipped_full == (cases[i].err == EAGAIN ? 1u : 0u));
        text = log_text(log);
        assert(strncmp(text, "SIMULATED sensor=light ", 23) == 0);
        if (strstr(text, cases[i].event) == NULL) {
            fprintf(stderr, "missing \"%s\" in: %s", cases[i].event, text);
            assert(0);
        }
        assert(strchr(text, '\n') == text + strlen(text) - 1);  /* 1 line */
        assert(strstr(text, "mono_errno") == NULL);   /* the clock was ok */
        /* after a skipped (EAGAIN) heartbeat, the next one is sent */
        if (cases[i].want == 0) {
            assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == 0);
            assert(hb.sent == 1);
        }
        assert(fclose(log) == 0);
    }
}

/* test_pipe_event_clock_failure: when the heartbeat's clock read fails,
 * the heartbeat_pipe_full and heartbeat_pipe_failed lines say
 * mono_ns=none and end with mono_errno=<e> (the capture log's
 * convention); no time is invented. The pipe result is unchanged. */
static void test_pipe_event_clock_failure(void)
{
    static const struct {
        int err;
        int want;
        const char *start;
    } cases[] = {
        {EAGAIN, 0, "SIMULATED sensor=soil event=heartbeat_pipe_full tick=4 "
                    "mono_ns=none fd=7 errno=11 "},
        {EPIPE, EPIPE, "SIMULATED sensor=soil event=heartbeat_pipe_failed "
                       "tick=4 mono_ns=none fd=7 errno=32 "},
    };
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        world w;
        capture_env env;
        capture_hb_pipe hb;
        capture_heartbeat h = beat(CAPTURE_SENSOR_SOIL, CAPTURE_STATE_OK, 4);
        FILE *log = tmpfile();
        const char *text;
        size_t len;

        assert(log != NULL);
        memset(&w, 0, sizeof w);
        w.now_ns = 5 * SEC;            /* must not appear: the read fails */
        w.clock_errno = EINVAL;
        w.script_errno[0] = cases[i].err;
        w.script_len[0] = -1;
        w.script_n = 1;
        setup(&w, &env, &hb, CAPTURE_SENSOR_SOIL, log);
        assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == cases[i].want);
        assert(hb.clock_failures == 1 && hb.sent == 0);
        text = log_text(log);
        len = strlen(text);
        if (strncmp(text, cases[i].start, strlen(cases[i].start)) != 0) {
            fprintf(stderr, "want \"%s\" at the start of: %s",
                    cases[i].start, text);
            assert(0);
        }
        assert(len > 15 && strcmp(text + len - 15, " mono_errno=22\n") == 0);
        assert(strstr(text, "5000000000") == NULL);
        assert(strchr(text, '\n') == text + len - 1);       /* one line */
        assert(fclose(log) == 0);
    }
}

/* test_prepare_exit_status: an invalid descriptor (EBADF, EINVAL) is a
 * configuration error, exit 2; another failed fcntl is exit 1. */
static void test_prepare_exit_status(void)
{
    int p[2];

    assert(capture_hb_pipe_prepare_exit_status(0) == 0);
    assert(capture_hb_pipe_prepare_exit_status(EBADF) == 2);
    assert(capture_hb_pipe_prepare_exit_status(EINVAL) == 2);
    assert(capture_hb_pipe_prepare_exit_status(EIO) == 1);
    assert(capture_hb_pipe_prepare_exit_status(EPERM) == 1);
    assert(capture_hb_pipe_prepare_exit_status(ENOMEM) == 1);
    /* the real cases */
    assert(pipe(p) == 0);
    assert(capture_hb_pipe_prepare_exit_status(
               capture_hb_pipe_prepare_fd(p[0])) == 2);   /* read-only */
    assert(capture_hb_pipe_prepare_exit_status(
               capture_hb_pipe_prepare_fd(p[1])) == 0);
    assert(close(p[0]) == 0 && close(p[1]) == 0);
    assert(capture_hb_pipe_prepare_exit_status(
               capture_hb_pipe_prepare_fd(p[1])) == 2);   /* not open */
}

/* test_real_pipe: prepare_fd sets O_NONBLOCK; a full pipe gives EAGAIN
 * (skipped, 0); a closed read end gives EPIPE (returned). */
static void test_real_pipe(void)
{
    world w;
    capture_env env;
    capture_hb_pipe hb;
    capture_sink inner = {inner_sample, inner_heartbeat, NULL};
    capture_heartbeat h = beat(CAPTURE_SENSOR_SOIL, CAPTURE_STATE_OK, 5);
    uint8_t got[HEARTBEAT_MESSAGE_BYTES];
    heartbeat_message m;
    FILE *log = tmpfile();
    int p[2];
    int flags;
    unsigned sent = 0;

    assert(log != NULL);
    assert(pipe(p) == 0);
    assert(capture_hb_pipe_prepare_fd(p[0]) == EINVAL);    /* read end */
    flags = fcntl(p[1], F_GETFL);
    assert(flags >= 0 && (flags & O_NONBLOCK) == 0);
    assert(capture_hb_pipe_prepare_fd(p[1]) == 0);
    assert((fcntl(p[1], F_GETFL) & O_NONBLOCK) != 0);
    assert(capture_hb_pipe_prepare_fd(p[1]) == 0);        /* idempotent */

    memset(&w, 0, sizeof w);
    w.now_ns = 3 * SEC;
    memset(&env, 0, sizeof env);
    env.read_clock = fake_read_clock;
    env.ctx = &w;
    inner.ctx = &w;
    assert(capture_hb_pipe_init(&hb, &inner, p[1], CAPTURE_SENSOR_SOIL, &env,
                                log) == 0);
    assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == 0);
    assert(read(p[0], got, sizeof got) == (ssize_t)sizeof got);
    assert(heartbeat_decode(got, 2, &m) == HEARTBEAT_VALID &&
           m.mono_ns == (uint64_t)(3 * SEC));

    /* Fill the pipe: writes succeed until the first EAGAIN. */
    while (hb.skipped_full == 0) {
        assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == 0);
        assert(++sent < 1000000);
    }
    assert(strstr(log_text(log), "event=heartbeat_pipe_full tick=5 "
                                 "mono_ns=3000000000 fd=") != NULL);

    /* The supervisor is gone: EPIPE (SIGPIPE is ignored, as in
     * plant-capture). */
    assert(close(p[0]) == 0);
    assert(capture_hb_pipe_emit_heartbeat(&hb, &h) == EPIPE);
    assert(strstr(log_text(log), "event=heartbeat_pipe_failed tick=5 "
                                 "mono_ns=3000000000 fd=") != NULL);
    assert(close(p[1]) == 0);
    assert(capture_hb_pipe_prepare_fd(p[1]) == EBADF);     /* closed */
    assert(fclose(log) == 0);
}

/* main: run every test. */
int main(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    assert(sigemptyset(&sa.sa_mask) == 0);
    assert(sigaction(SIGPIPE, &sa, NULL) == 0);

    test_init_refuses();
    test_message();
    test_inner_failure();
    test_clock_failure();
    test_write_errors();
    test_pipe_event_clock_failure();
    test_prepare_exit_status();
    test_real_pipe();
    puts("SIMULATED capture heartbeat sender tests passed (hand-built "
         "heartbeats, fake clock, scripted writes and a real pipe; no "
         "sensor, /dev/i2c device, supervisor or hub used)");
    return 0;
}
