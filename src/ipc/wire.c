/*
 * src/ipc/wire.c: Wire v1: encode a capture sample as a storage record v1
 * with hub sequence 0, check a received message against every single-message
 * rule, and reassemble 48-byte messages from a stream with per-connection
 * rules. Pure: no I/O. Contract and rule order: ipc/wire.h.
 */

#include "ipc/wire.h"

#include "sensors/bh1750.h"
#include "sensors/i2c_transport.h"
#include "sensors/seesaw_soil.h"
#include "storage/capture_record.h"

#include <string.h>

/* from_record_result: a storage_record_* failure as a wire result. */
static wire_result from_record_result(storage_record_result r)
{
    switch (r) {
    case STORAGE_RECORD_OK:
        return WIRE_OK;
    case STORAGE_RECORD_BAD_MAGIC:
        return WIRE_BAD_MAGIC;
    case STORAGE_RECORD_BAD_VERSION:
        return WIRE_BAD_VERSION;
    case STORAGE_RECORD_BAD_CRC:
        return WIRE_BAD_CRC;
    case STORAGE_RECORD_ARGUMENT:
    default:
        return WIRE_ARGUMENT;
    }
}

/* wire_encode_sample: see wire.h. */
wire_result wire_encode_sample(const capture_sample *s,
                               uint8_t out[WIRE_MESSAGE_SIZE_BYTES])
{
    storage_record rec;

    if (s == NULL || out == NULL) {
        return WIRE_ARGUMENT;
    }
    storage_record_from_sample(s, 0, &rec);
    return from_record_result(storage_record_encode(&rec, out));
}

/* max_stage: the highest failure stage for this record type. */
static uint8_t max_stage(uint8_t record_type)
{
    return record_type == STORAGE_RECORD_TYPE_LIGHT
               ? (uint8_t)BH1750_STAGE_READ
               : (uint8_t)SOIL_STAGE_RANGE;
}

/*
 * check_stages: a valid record has stage, I2C status and errno all 0; an
 * invalid one has a stage from its own sensor's list (1..max) and a
 * defined i2c_status. Any errno is kept for an invalid record.
 */
static wire_result check_stages(const storage_record *r)
{
    if (r->flags & STORAGE_FLAG_VALID) {
        if (r->failure_stage != 0 || r->i2c_status != 0 ||
            r->os_errno != 0) {
            return WIRE_BAD_STAGE;
        }
        return WIRE_OK;
    }
    if (r->failure_stage == 0 ||
        r->failure_stage > max_stage(r->record_type) ||
        r->i2c_status > (uint8_t)I2C_STATUS_SCRIPT_MISMATCH) {
        return WIRE_BAD_STAGE;
    }
    return WIRE_OK;
}

/*
 * check_value: valid soil at most 4095 counts, valid light at most
 * WIRE_LIGHT_MAX_VALID_MLX; invalid light 0; invalid soil 0 except for
 * the HW_ID and RANGE stages, which carry the rejected value.
 */
static wire_result check_value(const storage_record *r)
{
    int is_light = r->record_type == STORAGE_RECORD_TYPE_LIGHT;

    if (r->flags & STORAGE_FLAG_VALID) {
        uint32_t max_value = is_light ? WIRE_LIGHT_MAX_VALID_MLX
                                      : SOIL_CAPACITANCE_MAX_VALID_COUNTS;

        return r->sensor_value <= max_value ? WIRE_OK : WIRE_BAD_VALUE;
    }
    if (!is_light && (r->failure_stage == SOIL_STAGE_HW_ID ||
                      r->failure_stage == SOIL_STAGE_RANGE)) {
        return WIRE_OK;
    }
    return r->sensor_value == 0 ? WIRE_OK : WIRE_BAD_VALUE;
}

/* check_time: TIME_UNAVAILABLE set exactly when a timestamp is 0. */
static wire_result check_time(const storage_record *r)
{
    int any_missing = r->wall_clock_ns == 0 || r->monotonic_ns == 0;
    int flagged = (r->flags & STORAGE_FLAG_TIME_UNAVAILABLE) != 0;

    return any_missing == flagged ? WIRE_OK : WIRE_BAD_TIME;
}

/* check_fields: every single-message rule after the header, in order. */
static wire_result check_fields(const storage_record *r, int hub_simulated)
{
    int simulated = (r->flags & STORAGE_FLAG_SIMULATED) != 0;
    wire_result res;

    if (r->record_type != STORAGE_RECORD_TYPE_LIGHT &&
        r->record_type != STORAGE_RECORD_TYPE_SOIL) {
        return WIRE_BAD_TYPE;
    }
    if (r->sequence != 0) {
        return WIRE_BAD_HUB_SEQUENCE;
    }
    if (r->source_sequence == 0) {
        return WIRE_BAD_SOURCE_SEQUENCE;
    }
    if ((r->flags & (uint16_t)~WIRE_FLAGS_USED_MASK) != 0) {
        return WIRE_BAD_FLAGS;
    }
    if (simulated != (hub_simulated != 0)) {
        return WIRE_SIMULATED_MISMATCH;
    }
    res = check_stages(r);
    if (res != WIRE_OK) {
        return res;
    }
    res = check_value(r);
    if (res != WIRE_OK) {
        return res;
    }
    return check_time(r);
}

/* wire_check: see wire.h. */
wire_result wire_check(const uint8_t in[WIRE_MESSAGE_SIZE_BYTES],
                       int hub_simulated, storage_record *out)
{
    storage_record rec;
    wire_result res;

    if (in == NULL || out == NULL) {
        return WIRE_ARGUMENT;
    }
    res = from_record_result(storage_record_decode(in, &rec));
    if (res != WIRE_OK) {
        return res;
    }
    res = check_fields(&rec, hub_simulated);
    if (res != WIRE_OK) {
        return res;
    }
    *out = rec;
    return WIRE_OK;
}

/* wire_stream_init: see wire.h. */
void wire_stream_init(wire_stream *st, int hub_simulated)
{
    memset(st, 0, sizeof *st);
    st->hub_simulated = hub_simulated != 0;
}

/*
 * check_connection: the per-connection rules for an accepted message:
 * the connection's sensor, then an increasing source sequence.
 */
static wire_result check_connection(const wire_stream *st,
                                    const storage_record *r)
{
    if (st->record_type == 0) {
        return WIRE_OK;   /* the first message sets both */
    }
    if (r->record_type != st->record_type) {
        return WIRE_WRONG_SENSOR;
    }
    if (r->source_sequence <= st->last_source_sequence) {
        return WIRE_SEQUENCE_NOT_INCREASING;
    }
    return WIRE_OK;
}

/* wire_stream_next: see wire.h. */
wire_result wire_stream_next(wire_stream *st, const uint8_t *data,
                             size_t len, size_t *used_bytes,
                             storage_record *out)
{
    storage_record rec;
    size_t take;
    wire_result res;

    if (used_bytes != NULL) {
        *used_bytes = 0;
    }
    if (st == NULL || used_bytes == NULL || out == NULL ||
        (data == NULL && len > 0)) {
        return WIRE_ARGUMENT;
    }
    if (st->failed) {
        return WIRE_STREAM_FAILED;
    }
    take = WIRE_MESSAGE_SIZE_BYTES - st->have_bytes;
    if (take > len) {
        take = len;
    }
    if (take > 0) {
        memcpy(st->buf + st->have_bytes, data, take);
        st->have_bytes += take;
    }
    *used_bytes = take;
    if (st->have_bytes < WIRE_MESSAGE_SIZE_BYTES) {
        return WIRE_NEED_MORE;
    }
    st->have_bytes = 0;
    res = wire_check(st->buf, st->hub_simulated, &rec);
    if (res == WIRE_OK) {
        res = check_connection(st, &rec);
    }
    if (res != WIRE_OK) {
        st->failed = 1;
        return res;
    }
    st->record_type = rec.record_type;
    st->last_source_sequence = rec.source_sequence;
    *out = rec;
    return WIRE_OK;
}

/* wire_stream_partial_bytes: see wire.h. */
size_t wire_stream_partial_bytes(const wire_stream *st)
{
    return st != NULL ? st->have_bytes : 0;
}

/* wire_result_name: see wire.h. */
const char *wire_result_name(wire_result r)
{
    switch (r) {
    case WIRE_OK:
        return "OK";
    case WIRE_NEED_MORE:
        return "NEED_MORE";
    case WIRE_ARGUMENT:
        return "ARGUMENT";
    case WIRE_BAD_MAGIC:
        return "BAD_MAGIC";
    case WIRE_BAD_VERSION:
        return "BAD_VERSION";
    case WIRE_BAD_CRC:
        return "BAD_CRC";
    case WIRE_BAD_TYPE:
        return "BAD_TYPE";
    case WIRE_BAD_HUB_SEQUENCE:
        return "BAD_HUB_SEQUENCE";
    case WIRE_BAD_SOURCE_SEQUENCE:
        return "BAD_SOURCE_SEQUENCE";
    case WIRE_BAD_FLAGS:
        return "BAD_FLAGS";
    case WIRE_SIMULATED_MISMATCH:
        return "SIMULATED_MISMATCH";
    case WIRE_BAD_STAGE:
        return "BAD_STAGE";
    case WIRE_BAD_VALUE:
        return "BAD_VALUE";
    case WIRE_BAD_TIME:
        return "BAD_TIME";
    case WIRE_WRONG_SENSOR:
        return "WRONG_SENSOR";
    case WIRE_SEQUENCE_NOT_INCREASING:
        return "SEQUENCE_NOT_INCREASING";
    case WIRE_STREAM_FAILED:
        return "STREAM_FAILED";
    }
    return "UNKNOWN";
}
