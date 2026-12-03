#include "ipc/heartbeat.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/*
 * Tests of heartbeat contract v1 (ipc/heartbeat.h; agreed). Plain
 * byte arrays only: no pipe, process or clock is used, and no value here
 * is a measurement.
 */

/* What the reader reported, in order. */
typedef struct {
    heartbeat_check checks[8];
    heartbeat_message msgs[8];
    int got_msg[8];
    size_t n;
} seen;

/* on_message: record one reader callback. */
static void on_message(void *ctx, heartbeat_check check,
                       const heartbeat_message *msg)
{
    seen *s = ctx;

    assert(s->n < 8);
    s->checks[s->n] = check;
    s->got_msg[s->n] = msg != NULL;
    if (msg != NULL) {
        s->msgs[s->n] = *msg;
    }
    s->n++;
}

/* test_golden: the exact bytes of one message (little-endian time). */
static void test_golden(void)
{
    static const uint8_t want[HEARTBEAT_MESSAGE_BYTES] = {
        0x50, 0x4D, 0x48, 0x42, 0x01, 0x02, 0x01, 0x00,
        0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01
    };
    uint8_t out[HEARTBEAT_MESSAGE_BYTES];
    heartbeat_message m;

    assert(heartbeat_encode(HEARTBEAT_PROCESS_SOIL, HEARTBEAT_STATE_DEGRADED,
                            UINT64_C(0x0102030405060708), out) == 0);
    assert(memcmp(out, want, sizeof want) == 0);
    assert(heartbeat_decode(want, HEARTBEAT_PROCESS_SOIL, &m) ==
           HEARTBEAT_VALID);
    assert(m.process == 2 && m.state == 1 &&
           m.mono_ns == UINT64_C(0x0102030405060708));

    /* 0 means "clock read failed" and still decodes; so does the top. */
    assert(heartbeat_encode(HEARTBEAT_PROCESS_HUB, HEARTBEAT_STATE_OK, 0,
                            out) == 0);
    assert(heartbeat_decode(out, HEARTBEAT_PROCESS_HUB, &m) ==
           HEARTBEAT_VALID && m.mono_ns == 0);
    assert(heartbeat_encode(HEARTBEAT_PROCESS_LIGHT, HEARTBEAT_STATE_OK,
                            UINT64_MAX, out) == 0);
    assert(heartbeat_decode(out, HEARTBEAT_PROCESS_LIGHT, &m) ==
           HEARTBEAT_VALID && m.mono_ns == UINT64_MAX);
}

/* test_encode_refuses: undefined process or state values. */
static void test_encode_refuses(void)
{
    uint8_t out[HEARTBEAT_MESSAGE_BYTES];
    uint8_t before[HEARTBEAT_MESSAGE_BYTES];

    memset(out, 0xAA, sizeof out);
    memcpy(before, out, sizeof out);
    assert(heartbeat_encode(0, 0, 1, out) == -1);
    assert(heartbeat_encode(4, 0, 1, out) == -1);
    assert(heartbeat_encode(1, 2, 1, out) == -1);
    assert(memcmp(out, before, sizeof out) == 0);
}

/* test_each_field: every invalid field gives its own reason, in byte
 * order, and leaves *out untouched. */
static void test_each_field(void)
{
    uint8_t good[HEARTBEAT_MESSAGE_BYTES];
    uint8_t b[HEARTBEAT_MESSAGE_BYTES];
    heartbeat_message m;
    unsigned i;

    assert(heartbeat_encode(HEARTBEAT_PROCESS_LIGHT, HEARTBEAT_STATE_OK, 5,
                            good) == 0);
    for (i = 0; i < 4; i++) {
        memcpy(b, good, sizeof b);
        b[i] ^= 0x20;
        assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_MAGIC);
    }
    memcpy(b, good, sizeof b);
    b[4] = 0;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_VERSION);
    b[4] = 2;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_VERSION);

    memcpy(b, good, sizeof b);
    b[5] = 0;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_PROCESS);
    b[5] = 4;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_PROCESS);
    b[5] = 2;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_WRONG_PROCESS);
    assert(heartbeat_decode(b, 2, NULL) == HEARTBEAT_VALID);

    memcpy(b, good, sizeof b);
    b[6] = 2;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_STATE);
    memcpy(b, good, sizeof b);
    b[7] = 1;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_RESERVED);

    /* Two bad fields: the earlier byte wins. */
    memcpy(b, good, sizeof b);
    b[4] = 9;
    b[7] = 1;
    assert(heartbeat_decode(b, 1, NULL) == HEARTBEAT_BAD_VERSION);

    memset(&m, 0x5A, sizeof m);
    b[4] = 1;
    assert(heartbeat_decode(b, 1, &m) == HEARTBEAT_BAD_RESERVED);
    assert(m.process == 0x5A && m.state == 0x5A);
}

/* test_reader_split_and_combined: one message over several reads, and
 * several messages (one bad) in a single read. */
static void test_reader_split_and_combined(void)
{
    uint8_t m1[HEARTBEAT_MESSAGE_BYTES];
    uint8_t m2[HEARTBEAT_MESSAGE_BYTES];
    uint8_t both[3 * HEARTBEAT_MESSAGE_BYTES + 5];
    heartbeat_reader r;
    seen s;

    assert(heartbeat_encode(3, 0, 111, m1) == 0);
    assert(heartbeat_encode(3, 0, 222, m2) == 0);

    memset(&s, 0, sizeof s);
    heartbeat_reader_init(&r, 3);
    heartbeat_reader_feed(&r, m1, 1, on_message, &s);
    heartbeat_reader_feed(&r, m1 + 1, 7, on_message, &s);
    assert(s.n == 0 && r.have == 8);
    heartbeat_reader_feed(&r, m1 + 8, 8, on_message, &s);
    assert(s.n == 1 && s.checks[0] == HEARTBEAT_VALID && s.got_msg[0] &&
           s.msgs[0].mono_ns == 111 && r.have == 0);

    memset(&s, 0, sizeof s);
    memcpy(both, m1, 16);
    memcpy(both + 16, m2, 16);
    memcpy(both + 32, m2, 16);
    both[32 + 7] = 1;                       /* bad reserved byte */
    memcpy(both + 48, m1, 5);               /* start of a fourth */
    heartbeat_reader_feed(&r, both, sizeof both, on_message, &s);
    assert(s.n == 3);
    assert(s.checks[0] == HEARTBEAT_VALID && s.msgs[0].mono_ns == 111);
    assert(s.checks[1] == HEARTBEAT_VALID && s.msgs[1].mono_ns == 222);
    assert(s.checks[2] == HEARTBEAT_BAD_RESERVED && !s.got_msg[2]);
    assert(r.have == 5);

    /* End-of-file: the partial fourth message is discarded and counted. */
    assert(heartbeat_reader_discard(&r) == 5);
    assert(heartbeat_reader_discard(&r) == 0);

    /* A zero-length feed changes nothing. */
    memset(&s, 0, sizeof s);
    heartbeat_reader_feed(&r, m1, 0, on_message, &s);
    assert(s.n == 0 && r.have == 0);
}

/* test_reader_resyncs_never: the format has no resync. One stray byte
 * shifts every later message, so all of them are malformed and the child
 * is treated as hung: the contract says malformed messages never reset
 * the hang timer. */
static void test_reader_stray_byte(void)
{
    uint8_t buf[1 + 2 * HEARTBEAT_MESSAGE_BYTES];
    heartbeat_reader r;
    seen s;

    buf[0] = 0x00;
    assert(heartbeat_encode(1, 0, 1, buf + 1) == 0);
    assert(heartbeat_encode(1, 0, 2, buf + 17) == 0);
    memset(&s, 0, sizeof s);
    heartbeat_reader_init(&r, 1);
    heartbeat_reader_feed(&r, buf, sizeof buf, on_message, &s);
    assert(s.n == 2 && s.checks[0] == HEARTBEAT_BAD_MAGIC &&
           s.checks[1] == HEARTBEAT_BAD_MAGIC && r.have == 1);
}

/* test_names: log names and the process name parser. */
static void test_names(void)
{
    assert(strcmp(heartbeat_check_name(HEARTBEAT_WRONG_PROCESS),
                  "wrong_process") == 0);
    assert(strcmp(heartbeat_check_name((heartbeat_check)99), "unknown") == 0);
    assert(strcmp(heartbeat_process_name(2), "soil") == 0);
    assert(strcmp(heartbeat_process_name(0), "unknown") == 0);
    assert(strcmp(heartbeat_state_name(1), "DEGRADED") == 0);
    assert(strcmp(heartbeat_state_name(7), "unknown") == 0);
    assert(heartbeat_process_from_name("light", 5) == 1);
    assert(heartbeat_process_from_name("soil", 4) == 2);
    assert(heartbeat_process_from_name("hub", 3) == 3);
    assert(heartbeat_process_from_name("hu", 2) == 0);
    assert(heartbeat_process_from_name("hubs", 4) == 0);
    assert(heartbeat_process_from_name("", 0) == 0);
}

/* main: run every test. */
int main(void)
{
    test_golden();
    test_encode_refuses();
    test_each_field();
    test_reader_split_and_combined();
    test_reader_stray_byte();
    test_names();
    printf("SIMULATED test_heartbeat: all heartbeat tests passed "
           "(byte arrays only; contract v1)\n");
    return 0;
}
