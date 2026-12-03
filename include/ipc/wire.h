#ifndef IPC_WIRE_H
#define IPC_WIRE_H

#include "sensors/capture.h"
#include "storage/record.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Wire v1: the capture-to-hub message. See "Message contract (wire v1)"
 * in docs/design.md, which this module implements; the design is the
 * authority if the two disagree.
 *
 * A wire v1 message is one 48-byte storage record v1 (storage/record.h)
 * with the hub sequence number 0. Capture fills in every other field.
 * The same module encodes messages for the capture sink and checks them
 * for the hub, so both sides use one set of rules.
 *
 * wire_check applies every rule that needs only the message itself, in
 * this order, and reports the first that fails:
 *   header (magic, version, CRC), type, hub sequence, source sequence,
 *   flags, SIMULATED, stages, sensor values, timestamps.
 * wire_stream adds the per-connection rules (one sensor per connection,
 * increasing source sequence numbers) and reassembles 48-byte messages
 * from a SOCK_STREAM byte stream.
 *
 * Timestamps: 0 means "missing" for both clocks. TIME_UNAVAILABLE set
 * means at least one timestamp is 0; clear means neither is. A real clock
 * reading of exactly 0 is therefore reported as missing, never invented
 * (a documented wire v1 limitation).
 */

#define WIRE_VERSION 1
#define WIRE_MESSAGE_SIZE_BYTES STORAGE_RECORD_SIZE_BYTES

/* Flag bits 0-3 are defined in wire v1; bits 4-15 must be 0. */
#define WIRE_FLAGS_USED_MASK UINT16_C(0x000F)

/*
 * The largest valid light reading: bh1750_raw_to_mlx(65535). A constant,
 * so the hub does not link the driver; tests/test_wire.c checks it
 * against the driver.
 */
#define WIRE_LIGHT_MAX_VALID_MLX UINT32_C(54612500)

typedef enum {
    WIRE_OK = 0,
    WIRE_NEED_MORE,            /* stream: no complete message yet */
    WIRE_ARGUMENT,             /* a NULL pointer; nothing written */
    WIRE_BAD_MAGIC,            /* header */
    WIRE_BAD_VERSION,          /* header: not wire (record) version 1 */
    WIRE_BAD_CRC,              /* header */
    WIRE_BAD_TYPE,             /* not light or soil; START is rejected */
    WIRE_BAD_HUB_SEQUENCE,     /* hub sequence number is not 0 */
    WIRE_BAD_SOURCE_SEQUENCE,  /* source sequence number is 0 */
    WIRE_BAD_FLAGS,            /* a bit outside WIRE_FLAGS_USED_MASK */
    WIRE_SIMULATED_MISMATCH,   /* SIMULATED differs from the hub's mode */
    WIRE_BAD_STAGE,            /* stage, I2C status or errno breaks a rule */
    WIRE_BAD_VALUE,            /* sensor value breaks a rule */
    WIRE_BAD_TIME,             /* TIME_UNAVAILABLE disagrees with a 0 */
    WIRE_WRONG_SENSOR,         /* stream: not this connection's sensor */
    WIRE_SEQUENCE_NOT_INCREASING, /* stream: source sequence did not rise */
    WIRE_STREAM_FAILED         /* stream: an earlier message was rejected */
} wire_result;

/*
 * wire_encode_sample: build the record for *s with hub sequence 0
 * (storage_record_from_sample) and write its 48 bytes into out. Returns
 * WIRE_OK or WIRE_ARGUMENT. It does not run wire_check: the hub applies
 * the contract.
 */
wire_result wire_encode_sample(const capture_sample *s,
                               uint8_t out[WIRE_MESSAGE_SIZE_BYTES]);

/*
 * wire_check: decode one message and apply every single-message rule.
 * hub_simulated is the hub's mode (nonzero: SIMULATED). On WIRE_OK,
 * *out holds the record; on any other result *out is left untouched.
 */
wire_result wire_check(const uint8_t in[WIRE_MESSAGE_SIZE_BYTES],
                       int hub_simulated, storage_record *out);

/* One connection's receive state. Use only through the functions below. */
typedef struct {
    uint8_t buf[WIRE_MESSAGE_SIZE_BYTES];
    size_t have_bytes;              /* bytes of the next message so far */
    int hub_simulated;
    uint8_t record_type;            /* 0 until the first accepted message */
    uint32_t last_source_sequence;  /* valid once record_type is set */
    int failed;                     /* sticky after a rejected message */
} wire_stream;

/* wire_stream_init: an empty connection for a hub in this mode. */
void wire_stream_init(wire_stream *st, int hub_simulated);

/*
 * wire_stream_next: take bytes from data[0..len) until one message is
 * complete or the data is used up, and set *used_bytes to how many were
 * taken. Returns:
 * - WIRE_NEED_MORE: all len bytes taken, no complete message yet;
 * - WIRE_OK: a message was completed and accepted, *out holds it;
 * - any rejection: the completed message broke a rule. The stream then
 *   fails for good, because a byte stream cannot be realigned after a
 *   bad message; the caller closes the connection;
 * - WIRE_STREAM_FAILED: called after a rejection, nothing taken;
 * - WIRE_ARGUMENT: st, used_bytes or out is NULL, or data is NULL with
 *   len > 0; nothing taken (*used_bytes is 0 when it is not NULL).
 * The caller loops while bytes remain and the result is WIRE_OK.
 */
wire_result wire_stream_next(wire_stream *st, const uint8_t *data,
                             size_t len, size_t *used_bytes,
                             storage_record *out);

/*
 * wire_stream_partial_bytes: bytes of an incomplete message held now. At
 * end-of-file, a nonzero value is a partial message to discard and count.
 */
size_t wire_stream_partial_bytes(const wire_stream *st);

/* wire_result_name: stable text for logs, e.g. "BAD_CRC". */
const char *wire_result_name(wire_result r);

#endif
