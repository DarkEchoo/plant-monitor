/*
 * src/ipc/heartbeat.c: Heartbeat contract v1: encode, decode and name
 * messages, and reassemble whole messages from pipe reads (heartbeat_reader).
 * Pure: no I/O; the callers own the pipe. Layout and rules: ipc/heartbeat.h.
 */

#include "ipc/heartbeat.h"

#include <string.h>

/* heartbeat_encode: see heartbeat.h. */
int heartbeat_encode(unsigned process, unsigned state, uint64_t mono_ns,
                     uint8_t out[HEARTBEAT_MESSAGE_BYTES])
{
    unsigned i;

    if (process < HEARTBEAT_PROCESS_LIGHT || process > HEARTBEAT_PROCESS_HUB ||
        state > HEARTBEAT_STATE_DEGRADED) {
        return -1;
    }
    out[0] = HEARTBEAT_MAGIC_0;
    out[1] = HEARTBEAT_MAGIC_1;
    out[2] = HEARTBEAT_MAGIC_2;
    out[3] = HEARTBEAT_MAGIC_3;
    out[4] = (uint8_t)HEARTBEAT_VERSION;
    out[5] = (uint8_t)process;
    out[6] = (uint8_t)state;
    out[7] = 0;
    for (i = 0; i < 8; i++) {
        out[8 + i] = (uint8_t)(mono_ns >> (8 * i));
    }
    return 0;
}

/* heartbeat_decode: see heartbeat.h. */
heartbeat_check heartbeat_decode(const uint8_t in[HEARTBEAT_MESSAGE_BYTES],
                                 unsigned expected_process,
                                 heartbeat_message *out)
{
    uint64_t mono_ns = 0;
    unsigned i;

    if (in[0] != HEARTBEAT_MAGIC_0 || in[1] != HEARTBEAT_MAGIC_1 ||
        in[2] != HEARTBEAT_MAGIC_2 || in[3] != HEARTBEAT_MAGIC_3) {
        return HEARTBEAT_BAD_MAGIC;
    }
    if (in[4] != HEARTBEAT_VERSION) {
        return HEARTBEAT_BAD_VERSION;
    }
    if (in[5] < HEARTBEAT_PROCESS_LIGHT || in[5] > HEARTBEAT_PROCESS_HUB) {
        return HEARTBEAT_BAD_PROCESS;
    }
    if (in[5] != expected_process) {
        return HEARTBEAT_WRONG_PROCESS;
    }
    if (in[6] > HEARTBEAT_STATE_DEGRADED) {
        return HEARTBEAT_BAD_STATE;
    }
    if (in[7] != 0) {
        return HEARTBEAT_BAD_RESERVED;
    }
    for (i = 0; i < 8; i++) {
        mono_ns |= (uint64_t)in[8 + i] << (8 * i);
    }
    if (out != NULL) {
        out->process = in[5];
        out->state = in[6];
        out->mono_ns = mono_ns;
    }
    return HEARTBEAT_VALID;
}

/* heartbeat_check_name: see heartbeat.h. */
const char *heartbeat_check_name(heartbeat_check check)
{
    switch (check) {
    case HEARTBEAT_VALID: return "valid";
    case HEARTBEAT_BAD_MAGIC: return "bad_magic";
    case HEARTBEAT_BAD_VERSION: return "bad_version";
    case HEARTBEAT_BAD_PROCESS: return "bad_process";
    case HEARTBEAT_WRONG_PROCESS: return "wrong_process";
    case HEARTBEAT_BAD_STATE: return "bad_state";
    case HEARTBEAT_BAD_RESERVED: return "bad_reserved";
    }
    return "unknown";
}

/* heartbeat_process_name: see heartbeat.h. */
const char *heartbeat_process_name(unsigned process)
{
    switch (process) {
    case HEARTBEAT_PROCESS_LIGHT: return "light";
    case HEARTBEAT_PROCESS_SOIL: return "soil";
    case HEARTBEAT_PROCESS_HUB: return "hub";
    default: return "unknown";
    }
}

/* heartbeat_state_name: see heartbeat.h. */
const char *heartbeat_state_name(unsigned state)
{
    switch (state) {
    case HEARTBEAT_STATE_OK: return "OK";
    case HEARTBEAT_STATE_DEGRADED: return "DEGRADED";
    default: return "unknown";
    }
}

/* heartbeat_process_from_name: see heartbeat.h. */
unsigned heartbeat_process_from_name(const char *name, size_t len)
{
    unsigned p;

    for (p = HEARTBEAT_PROCESS_LIGHT; p <= HEARTBEAT_PROCESS_HUB; p++) {
        const char *want = heartbeat_process_name(p);

        if (strlen(want) == len && memcmp(name, want, len) == 0) {
            return p;
        }
    }
    return 0;
}

/* heartbeat_reader_init: see heartbeat.h. */
void heartbeat_reader_init(heartbeat_reader *r, unsigned expected_process)
{
    memset(r, 0, sizeof *r);
    r->expected_process = expected_process;
}

/* heartbeat_reader_feed: see heartbeat.h. */
void heartbeat_reader_feed(heartbeat_reader *r, const uint8_t *data,
                           size_t len, heartbeat_on_message on_message,
                           void *ctx)
{
    while (len > 0) {
        size_t take = HEARTBEAT_MESSAGE_BYTES - r->have;
        heartbeat_message msg;
        heartbeat_check check;

        if (take > len) {
            take = len;
        }
        memcpy(r->buf + r->have, data, take);
        r->have += take;
        data += take;
        len -= take;
        if (r->have < HEARTBEAT_MESSAGE_BYTES) {
            return;
        }
        r->have = 0;
        check = heartbeat_decode(r->buf, r->expected_process, &msg);
        on_message(ctx, check, check == HEARTBEAT_VALID ? &msg : NULL);
    }
}

/* heartbeat_reader_discard: see heartbeat.h. */
size_t heartbeat_reader_discard(heartbeat_reader *r)
{
    size_t had = r->have;

    r->have = 0;
    return had;
}
