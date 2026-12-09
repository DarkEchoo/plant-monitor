#include "ipc/wire.h"
#include "sensors/bh1750.h"
#include "sensors/i2c_transport.h"
#include "sensors/seesaw_soil.h"
#include "storage/crc32.h"
#include "storage/record.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for wire v1 ("Message contract (wire v1)" in docs/design.md).
 * Every message is SIMULATED test data built in memory by the test: no
 * sensor, socket, clock or file is used, and no value is a measurement.
 * The hub-side rules are tested here; the sender side (the capture
 * socket sink) is tested in test_capture_socket.c.
 */

#define SEC UINT64_C(1000000000)
#define WALL_NS (UINT64_C(1700000000) * SEC)
#define MONO_NS (UINT64_C(5) * SEC)

/* valid_light: an accepted SIMULATED light message's fields. */
static storage_record valid_light(uint32_t source_sequence)
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.record_type = STORAGE_RECORD_TYPE_LIGHT;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.wall_clock_ns = WALL_NS;
    r.monotonic_ns = MONO_NS;
    r.sensor_value = 10000;
    r.source_sequence = source_sequence;
    return r;
}

/* valid_soil: an accepted SIMULATED soil message's fields. */
static storage_record valid_soil(uint32_t source_sequence)
{
    storage_record r = valid_light(source_sequence);

    r.record_type = STORAGE_RECORD_TYPE_SOIL;
    r.sensor_value = 500;
    return r;
}

/* invalid_of: r turned into a failed reading at stage with status. */
static storage_record invalid_of(storage_record r, uint8_t stage,
                                 uint8_t status, uint32_t value)
{
    r.flags &= (uint16_t)~STORAGE_FLAG_VALID;
    r.failure_stage = stage;
    r.i2c_status = status;
    r.os_errno = status == I2C_STATUS_OS_ERROR ? EIO : 0;
    r.sensor_value = value;
    return r;
}

/* encode: r's 48 bytes (any field values, CRC correct). */
static void encode(const storage_record *r,
                   uint8_t out[WIRE_MESSAGE_SIZE_BYTES])
{
    assert(storage_record_encode(r, out) == STORAGE_RECORD_OK);
}

/* sentinel: a record no message decodes to. */
static storage_record sentinel(void)
{
    storage_record r;

    memset(&r, 0xEE, sizeof r);
    return r;
}

/* same_fields: true if every field of a and b matches (not padding). */
static int same_fields(const storage_record *a, const storage_record *b)
{
    return a->record_type == b->record_type && a->flags == b->flags &&
           a->sequence == b->sequence &&
           a->wall_clock_ns == b->wall_clock_ns &&
           a->monotonic_ns == b->monotonic_ns &&
           a->sensor_value == b->sensor_value &&
           a->i2c_status == b->i2c_status &&
           a->failure_stage == b->failure_stage &&
           a->os_errno == b->os_errno &&
           a->source_sequence == b->source_sequence;
}

/* untouched: true if out still holds the sentinel. */
static int untouched(const storage_record *out)
{
    storage_record s = sentinel();

    return same_fields(out, &s);
}

/*
 * check_rec: wire_check on r's encoding in hub mode hub_simulated; on
 * any rejection it also asserts *out was left untouched.
 */
static wire_result check_rec(const storage_record *r, int hub_simulated)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    storage_record out = sentinel();
    wire_result res;

    encode(r, buf);
    res = wire_check(buf, hub_simulated, &out);
    if (res != WIRE_OK) {
        assert(untouched(&out));
    }
    return res;
}

/* reseal_crc: rewrite bytes 44-47 with the CRC of bytes 0-43. */
static void reseal_crc(uint8_t buf[WIRE_MESSAGE_SIZE_BYTES])
{
    uint32_t crc = storage_crc32(buf, STORAGE_RECORD_CRC_OFFSET);

    buf[44] = (uint8_t)(crc & 0xffu);
    buf[45] = (uint8_t)((crc >> 8) & 0xffu);
    buf[46] = (uint8_t)((crc >> 16) & 0xffu);
    buf[47] = (uint8_t)((crc >> 24) & 0xffu);
}

/* test_constants: the limits match the drivers and the design. */
static void test_constants(void)
{
    assert(WIRE_MESSAGE_SIZE_BYTES == 48);
    assert(WIRE_LIGHT_MAX_VALID_MLX == bh1750_raw_to_mlx(UINT16_MAX));
    assert(WIRE_LIGHT_MAX_VALID_MLX == UINT32_C(54612500));
    assert(BH1750_STAGE_READ == 7 && SOIL_STAGE_RANGE == 11);
    assert(I2C_STATUS_SCRIPT_MISMATCH == 4);
    assert(SOIL_CAPACITANCE_MAX_VALID_COUNTS == 4095u);
}

/* test_accept: valid and invalid readings of both sensors decode. */
static void test_accept(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    storage_record in = valid_light(1);
    storage_record out = sentinel();

    encode(&in, buf);
    assert(wire_check(buf, 1, &out) == WIRE_OK);
    assert(same_fields(&in, &out));

    in = valid_soil(2);
    assert(check_rec(&in, 1) == WIRE_OK);
    in = invalid_of(valid_light(3), BH1750_STAGE_READ, I2C_STATUS_OS_ERROR,
                    0);
    assert(check_rec(&in, 1) == WIRE_OK);
    in = invalid_of(valid_soil(4), SOIL_STAGE_MEASURE_READ,
                    I2C_STATUS_SHORT_TRANSFER, 0);
    assert(check_rec(&in, 1) == WIRE_OK);

    /* A LIVE hub accepts a LIVE message. */
    in = valid_soil(5);
    in.flags &= (uint16_t)~STORAGE_FLAG_SIMULATED;
    assert(check_rec(&in, 0) == WIRE_OK);
}

/* test_header: magic, version and CRC are checked first. */
static void test_header(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    storage_record in = valid_light(1);
    storage_record out = sentinel();

    encode(&in, buf);
    buf[0] ^= 0x01;
    reseal_crc(buf);
    assert(wire_check(buf, 1, &out) == WIRE_BAD_MAGIC);

    encode(&in, buf);
    buf[4] = 2;
    reseal_crc(buf);
    assert(wire_check(buf, 1, &out) == WIRE_BAD_VERSION);

    encode(&in, buf);
    buf[4] = 0;
    reseal_crc(buf);
    assert(wire_check(buf, 1, &out) == WIRE_BAD_VERSION);

    encode(&in, buf);
    buf[32] ^= 0x01;   /* a payload byte, CRC not resealed */
    assert(wire_check(buf, 1, &out) == WIRE_BAD_CRC);
    assert(untouched(&out));

    assert(wire_check(NULL, 1, &out) == WIRE_ARGUMENT);
    encode(&in, buf);
    assert(wire_check(buf, 1, NULL) == WIRE_ARGUMENT);
}

/* test_type: only light and soil; START from a sender is rejected. */
static void test_type(void)
{
    storage_record r = valid_light(1);
    static const uint8_t bad[] = {0, STORAGE_RECORD_TYPE_START, 4, 0xFF};
    size_t i;

    for (i = 0; i < sizeof bad; i++) {
        r.record_type = bad[i];
        assert(check_rec(&r, 1) == WIRE_BAD_TYPE);
    }
}

/* test_sequences: hub sequence must be 0, source sequence at least 1. */
static void test_sequences(void)
{
    storage_record r = valid_light(1);

    r.sequence = 1;
    assert(check_rec(&r, 1) == WIRE_BAD_HUB_SEQUENCE);
    r.sequence = UINT64_MAX;
    assert(check_rec(&r, 1) == WIRE_BAD_HUB_SEQUENCE);

    r = valid_light(0);
    assert(check_rec(&r, 1) == WIRE_BAD_SOURCE_SEQUENCE);
    r = valid_light(UINT32_MAX);
    assert(check_rec(&r, 1) == WIRE_OK);
}

/* test_flags: bits 4-15 unused, SIMULATED matches, UNTRUSTED either. */
static void test_flags(void)
{
    storage_record r = valid_light(1);
    unsigned bit;

    for (bit = 4; bit < 16; bit++) {
        r = valid_light(1);
        r.flags |= (uint16_t)(1u << bit);
        assert(check_rec(&r, 1) == WIRE_BAD_FLAGS);
    }

    r = valid_light(1);   /* SIMULATED message, LIVE hub */
    assert(check_rec(&r, 0) == WIRE_SIMULATED_MISMATCH);
    r.flags &= (uint16_t)~STORAGE_FLAG_SIMULATED;   /* LIVE, SIMULATED hub */
    assert(check_rec(&r, 1) == WIRE_SIMULATED_MISMATCH);
    assert(check_rec(&r, 0) == WIRE_OK);

    r = valid_light(1);
    r.flags |= STORAGE_FLAG_CLOCK_UNTRUSTED;
    assert(check_rec(&r, 1) == WIRE_OK);
}

/* test_valid_stages: a valid record has stage, status and errno 0. */
static void test_valid_stages(void)
{
    storage_record r = valid_light(1);

    r.failure_stage = BH1750_STAGE_ARGUMENT;
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    r = valid_soil(1);
    r.i2c_status = I2C_STATUS_INVALID_ARGUMENT;
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    r = valid_soil(1);
    r.os_errno = EIO;
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
}

/*
 * test_invalid_stages: an invalid record has a nonzero stage from its
 * own sensor's list and a defined i2c_status; any errno is kept.
 */
static void test_invalid_stages(void)
{
    storage_record r;
    unsigned stage;

    for (stage = 1; stage <= BH1750_STAGE_READ; stage++) {
        r = invalid_of(valid_light(1), (uint8_t)stage, I2C_STATUS_OK, 0);
        assert(check_rec(&r, 1) == WIRE_OK);
    }
    r = invalid_of(valid_light(1), 0, I2C_STATUS_OK, 0);
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    r = invalid_of(valid_light(1), BH1750_STAGE_READ + 1, I2C_STATUS_OK, 0);
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    /* 11 is a soil stage, not a light one: decoded by record type. */
    r = invalid_of(valid_light(1), SOIL_STAGE_RANGE, I2C_STATUS_OK, 0);
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);

    for (stage = 1; stage <= SOIL_STAGE_RANGE; stage++) {
        r = invalid_of(valid_soil(1), (uint8_t)stage, I2C_STATUS_OK, 0);
        assert(check_rec(&r, 1) == WIRE_OK);
    }
    r = invalid_of(valid_soil(1), 0, I2C_STATUS_OK, 0);
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    r = invalid_of(valid_soil(1), SOIL_STAGE_RANGE + 1, I2C_STATUS_OK, 0);
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);

    r = invalid_of(valid_soil(1), SOIL_STAGE_RESET,
                   I2C_STATUS_SCRIPT_MISMATCH, 0);
    assert(check_rec(&r, 1) == WIRE_OK);
    r.i2c_status = I2C_STATUS_SCRIPT_MISMATCH + 1;
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);
    r.i2c_status = 0xFF;
    assert(check_rec(&r, 1) == WIRE_BAD_STAGE);

    /* errno is the driver's; 0xFFFF marks an unrepresentable one. */
    r = invalid_of(valid_light(1), BH1750_STAGE_READ, I2C_STATUS_OS_ERROR,
                   0);
    r.os_errno = UINT16_MAX;
    assert(check_rec(&r, 1) == WIRE_OK);
}

/* test_values: sensor value limits for valid and invalid readings. */
static void test_values(void)
{
    storage_record r = valid_soil(1);

    r.sensor_value = SOIL_CAPACITANCE_MAX_VALID_COUNTS;
    assert(check_rec(&r, 1) == WIRE_OK);
    r.sensor_value = SOIL_CAPACITANCE_MAX_VALID_COUNTS + 1;
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);
    r.sensor_value = 0;
    assert(check_rec(&r, 1) == WIRE_OK);

    r = valid_light(1);
    r.sensor_value = WIRE_LIGHT_MAX_VALID_MLX;
    assert(check_rec(&r, 1) == WIRE_OK);
    r.sensor_value = WIRE_LIGHT_MAX_VALID_MLX + 1;
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);
    r.sensor_value = UINT32_MAX;
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);

    /* Invalid light: always 0. */
    r = invalid_of(valid_light(1), BH1750_STAGE_READ, I2C_STATUS_OS_ERROR,
                   1);
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);

    /* Invalid soil: the rejected value only for HW_ID and RANGE. */
    r = invalid_of(valid_soil(1), SOIL_STAGE_HW_ID, I2C_STATUS_OK, 0x12);
    assert(check_rec(&r, 1) == WIRE_OK);
    r = invalid_of(valid_soil(1), SOIL_STAGE_RANGE, I2C_STATUS_OK, 5000);
    assert(check_rec(&r, 1) == WIRE_OK);
    r = invalid_of(valid_soil(1), SOIL_STAGE_MEASURE_READ,
                   I2C_STATUS_OS_ERROR, 1);
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);
    r = invalid_of(valid_soil(1), SOIL_STAGE_HW_ID_READ,
                   I2C_STATUS_OS_ERROR, 0x55);
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);
}

/* test_times: TIME_UNAVAILABLE set exactly when a timestamp is 0. */
static void test_times(void)
{
    storage_record r = valid_light(1);

    r.wall_clock_ns = 0;
    assert(check_rec(&r, 1) == WIRE_BAD_TIME);
    r.flags |= STORAGE_FLAG_TIME_UNAVAILABLE;
    assert(check_rec(&r, 1) == WIRE_OK);

    r = valid_light(1);
    r.monotonic_ns = 0;
    assert(check_rec(&r, 1) == WIRE_BAD_TIME);
    r.flags |= STORAGE_FLAG_TIME_UNAVAILABLE;
    assert(check_rec(&r, 1) == WIRE_OK);
    r.wall_clock_ns = 0;   /* both missing */
    assert(check_rec(&r, 1) == WIRE_OK);

    r = valid_light(1);    /* flag set, but both times present */
    r.flags |= STORAGE_FLAG_TIME_UNAVAILABLE;
    assert(check_rec(&r, 1) == WIRE_BAD_TIME);
}

/* test_order: the first failing rule, in the documented order, wins. */
static void test_order(void)
{
    storage_record r = valid_light(0);    /* source sequence 0 ... */

    r.record_type = STORAGE_RECORD_TYPE_START;   /* ... and START */
    assert(check_rec(&r, 1) == WIRE_BAD_TYPE);
    r = valid_light(1);
    r.sequence = 9;                       /* hub sequence ... */
    r.flags |= UINT16_C(0x0100);          /* ... and a reserved bit */
    assert(check_rec(&r, 1) == WIRE_BAD_HUB_SEQUENCE);
    r = valid_light(1);
    r.monotonic_ns = 0;                   /* time ... */
    r.sensor_value = UINT32_MAX;          /* ... and value */
    assert(check_rec(&r, 1) == WIRE_BAD_VALUE);
}

/*
 * test_encode_sample: the sender's encoding of a capture sample passes
 * wire_check, with hub sequence 0. A sample timestamp of 0 is encoded as
 * missing (TIME_UNAVAILABLE), so it still passes (the stored_time rule).
 */
static void test_encode_sample(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    capture_sample s;
    storage_record out = sentinel();

    memset(&s, 0, sizeof s);
    s.sensor = CAPTURE_SENSOR_SOIL;
    s.sequence = 3;
    s.is_simulated = 1;
    s.valid = 1;
    s.value = 500;
    s.wall_ns = (int64_t)WALL_NS;
    s.mono_ns = (int64_t)MONO_NS;
    s.clock_trust = CAPTURE_CLOCK_TRUSTED;
    assert(wire_encode_sample(&s, buf) == WIRE_OK);
    assert(wire_check(buf, 1, &out) == WIRE_OK);
    assert(out.sequence == 0 && out.source_sequence == 3);
    assert(out.record_type == STORAGE_RECORD_TYPE_SOIL);
    assert(out.sensor_value == 500);
    assert(out.flags == (STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED));

    s.mono_ns = 0;
    assert(wire_encode_sample(&s, buf) == WIRE_OK);
    assert(wire_check(buf, 1, &out) == WIRE_OK);
    assert(out.monotonic_ns == 0 && out.wall_clock_ns == WALL_NS);
    assert(out.flags & STORAGE_FLAG_TIME_UNAVAILABLE);

    assert(wire_encode_sample(NULL, buf) == WIRE_ARGUMENT);
    assert(wire_encode_sample(&s, NULL) == WIRE_ARGUMENT);
}

/* feed_all: wire_stream_next on the whole of data; the result. */
static wire_result feed_all(wire_stream *st, const uint8_t *data,
                            size_t len, size_t *used, storage_record *out)
{
    *used = 99;
    return wire_stream_next(st, data, len, used, out);
}

/*
 * test_stream_split: a message split anywhere, even byte by byte, is
 * assembled once all 48 bytes arrive.
 */
static void test_stream_split(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    storage_record in = valid_light(1);
    storage_record out;
    wire_stream st;
    size_t used;
    size_t i;

    encode(&in, buf);
    wire_stream_init(&st, 1);
    for (i = 0; i + 1 < sizeof buf; i++) {
        assert(feed_all(&st, buf + i, 1, &used, &out) == WIRE_NEED_MORE);
        assert(used == 1 && wire_stream_partial_bytes(&st) == i + 1);
    }
    assert(feed_all(&st, buf + i, 1, &used, &out) == WIRE_OK);
    assert(used == 1 && wire_stream_partial_bytes(&st) == 0);
    assert(same_fields(&in, &out));

    /* Three uneven pieces of the next message. */
    in = valid_light(2);
    encode(&in, buf);
    assert(feed_all(&st, buf, 5, &used, &out) == WIRE_NEED_MORE);
    assert(used == 5);
    assert(feed_all(&st, buf + 5, 40, &used, &out) == WIRE_NEED_MORE);
    assert(used == 40);
    assert(feed_all(&st, buf + 45, 3, &used, &out) == WIRE_OK);
    assert(used == 3 && out.source_sequence == 2);

    /* No bytes: nothing taken, still waiting. */
    assert(feed_all(&st, NULL, 0, &used, &out) == WIRE_NEED_MORE);
    assert(used == 0);
}

/*
 * test_stream_combined: several messages in one read come out one per
 * call, and the bytes after the last full message are kept.
 */
static void test_stream_combined(void)
{
    uint8_t buf[3 * WIRE_MESSAGE_SIZE_BYTES];
    storage_record in;
    storage_record out;
    wire_stream st;
    size_t used;
    size_t off = 0;
    uint32_t seq;

    for (seq = 1; seq <= 3; seq++) {
        in = valid_soil(seq);
        encode(&in, buf + (seq - 1) * WIRE_MESSAGE_SIZE_BYTES);
    }
    wire_stream_init(&st, 1);
    for (seq = 1; seq <= 2; seq++) {
        assert(feed_all(&st, buf + off, sizeof buf - 10 - off, &used,
                        &out) == WIRE_OK);
        assert(used == WIRE_MESSAGE_SIZE_BYTES);
        assert(out.source_sequence == seq);
        off += used;
    }
    assert(feed_all(&st, buf + off, sizeof buf - 10 - off, &used, &out) ==
           WIRE_NEED_MORE);
    assert(used == WIRE_MESSAGE_SIZE_BYTES - 10);
    off += used;
    /* End-of-file here: a 38-byte partial message to discard and count. */
    assert(wire_stream_partial_bytes(&st) == WIRE_MESSAGE_SIZE_BYTES - 10);
    assert(feed_all(&st, buf + off, 10, &used, &out) == WIRE_OK);
    assert(used == 10 && out.source_sequence == 3);
    assert(wire_stream_partial_bytes(&st) == 0);
}

/*
 * test_stream_connection_rules: the first accepted message sets the
 * sensor; later ones must match it and have a higher source sequence
 * (gaps allowed). Any rejection fails the stream for good.
 */
static void test_stream_connection_rules(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    storage_record in;
    storage_record out;
    wire_stream st;
    size_t used;

    wire_stream_init(&st, 1);
    in = valid_light(5);
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) == WIRE_OK);
    in = valid_light(8);   /* a gap: 6 and 7 missing, still accepted */
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) == WIRE_OK);

    in = valid_soil(9);
    encode(&in, buf);
    out = sentinel();
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_WRONG_SENSOR);
    assert(used == sizeof buf && untouched(&out));
    /* Sticky: even a good message is refused, and nothing is taken. */
    in = valid_light(10);
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_STREAM_FAILED);
    assert(used == 0 && untouched(&out));

    wire_stream_init(&st, 1);
    in = valid_soil(4);
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) == WIRE_OK);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_SEQUENCE_NOT_INCREASING);   /* the same number again */

    wire_stream_init(&st, 1);
    in = valid_soil(4);
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) == WIRE_OK);
    in = valid_soil(3);
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_SEQUENCE_NOT_INCREASING);

    /* A rejected first message does not set the sensor or sequence. */
    wire_stream_init(&st, 0);   /* a LIVE hub */
    in = valid_light(1);        /* SIMULATED */
    encode(&in, buf);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_SIMULATED_MISMATCH);
    assert(st.record_type == 0);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) ==
           WIRE_STREAM_FAILED);
}

/* test_stream_bad_bytes: a corrupt message fails the stream. */
static void test_stream_bad_bytes(void)
{
    uint8_t buf[2 * WIRE_MESSAGE_SIZE_BYTES];
    storage_record in = valid_light(1);
    storage_record out;
    wire_stream st;
    size_t used;

    encode(&in, buf);
    in = valid_light(2);
    encode(&in, buf + WIRE_MESSAGE_SIZE_BYTES);
    buf[20] ^= 0x40;   /* corrupt the first message */
    wire_stream_init(&st, 1);
    assert(feed_all(&st, buf, sizeof buf, &used, &out) == WIRE_BAD_CRC);
    assert(used == WIRE_MESSAGE_SIZE_BYTES);
    assert(feed_all(&st, buf + used, sizeof buf - used, &used, &out) ==
           WIRE_STREAM_FAILED);
    assert(used == 0);
}

/* test_stream_arguments: NULL arguments are refused, nothing taken. */
static void test_stream_arguments(void)
{
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES] = {0};
    storage_record out;
    wire_stream st;
    size_t used;

    wire_stream_init(&st, 1);
    assert(feed_all(&st, NULL, 1, &used, &out) == WIRE_ARGUMENT);
    assert(used == 0);
    assert(feed_all(&st, buf, 1, &used, NULL) == WIRE_ARGUMENT);
    assert(used == 0);
    assert(feed_all(NULL, buf, 1, &used, &out) == WIRE_ARGUMENT);
    assert(used == 0);
    assert(wire_stream_next(&st, buf, 1, NULL, &out) == WIRE_ARGUMENT);
    assert(wire_stream_partial_bytes(&st) == 0);
}

/* test_names: every result has stable text; unknown values say so. */
static void test_names(void)
{
    assert(strcmp(wire_result_name(WIRE_OK), "OK") == 0);
    assert(strcmp(wire_result_name(WIRE_NEED_MORE), "NEED_MORE") == 0);
    assert(strcmp(wire_result_name(WIRE_BAD_CRC), "BAD_CRC") == 0);
    assert(strcmp(wire_result_name(WIRE_SEQUENCE_NOT_INCREASING),
                  "SEQUENCE_NOT_INCREASING") == 0);
    assert(strcmp(wire_result_name(WIRE_STREAM_FAILED),
                  "STREAM_FAILED") == 0);
    assert(strcmp(wire_result_name((wire_result)99), "UNKNOWN") == 0);
}

/* main: run every SIMULATED wire test; abort on the first failure. */
int main(void)
{
    test_constants();
    test_accept();
    test_header();
    test_type();
    test_sequences();
    test_flags();
    test_valid_stages();
    test_invalid_stages();
    test_values();
    test_times();
    test_order();
    test_encode_sample();
    test_stream_split();
    test_stream_combined();
    test_stream_connection_rules();
    test_stream_bad_bytes();
    test_stream_arguments();
    test_names();

    puts("SIMULATED wire v1 tests passed (hand-built messages; no sensor, "
         "socket, clock or file used)");
    return 0;
}
