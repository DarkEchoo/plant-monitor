#ifndef IPC_HEARTBEAT_H
#define IPC_HEARTBEAT_H

#include <stddef.h>
#include <stdint.h>

/*
 * Heartbeat messages from a supervised child to plant-supervisor, one
 * pipe per child ("Heartbeat messages" in docs/design.md).
 *
 * STATUS: AGREED contract v1: proposed by Jesse and agreed by Michael on
 * PR #32 on 2026-12-03 (issue comment 7391333085), keeping the 60 s and
 * 30 s deadlines. plant-supervisor reads it, and plant-capture sends it
 * with --heartbeat-fd (capture_hb_pipe.h). plant-hub does not send it
 * yet; Michael writes the hub side.
 *
 * One message is 16 bytes, little-endian, sent with one write() (below
 * PIPE_BUF, so it is never interleaved or split by the kernel):
 *
 *   bytes 0-3   magic "PMHB"
 *   byte  4     version, HEARTBEAT_VERSION (1); any change to the layout
 *               or the meanings gets a new version
 *   byte  5     process: 1 light capture, 2 soil capture, 3 hub
 *   byte  6     state: 0 OK, 1 DEGRADED (alive, but its sensor is failing
 *               and being retried; never a reason to restart)
 *   byte  7     reserved, 0
 *   bytes 8-15  the sender's CLOCK_MONOTONIC in ns, 0 if the read failed
 *
 * The receiver uses its own receive time for hang detection, never
 * mono_ns. Nothing here does I/O: the supervisor reads the pipe and
 * feeds the bytes in, so every rule is tested with plain byte arrays.
 */

#define HEARTBEAT_MESSAGE_BYTES 16u
#define HEARTBEAT_VERSION 1u
#define HEARTBEAT_MAGIC_0 0x50u   /* 'P' */
#define HEARTBEAT_MAGIC_1 0x4Du   /* 'M' */
#define HEARTBEAT_MAGIC_2 0x48u   /* 'H' */
#define HEARTBEAT_MAGIC_3 0x42u   /* 'B' */

typedef enum {
    HEARTBEAT_PROCESS_LIGHT = 1,
    HEARTBEAT_PROCESS_SOIL = 2,
    HEARTBEAT_PROCESS_HUB = 3
} heartbeat_process;

typedef enum {
    HEARTBEAT_STATE_OK = 0,
    HEARTBEAT_STATE_DEGRADED = 1
} heartbeat_state;

/* The result of checking one whole message. */
typedef enum {
    HEARTBEAT_VALID = 0,
    HEARTBEAT_BAD_MAGIC,
    HEARTBEAT_BAD_VERSION,
    HEARTBEAT_BAD_PROCESS,     /* not 1, 2 or 3 */
    HEARTBEAT_WRONG_PROCESS,   /* valid, but not the expected child */
    HEARTBEAT_BAD_STATE,
    HEARTBEAT_BAD_RESERVED
} heartbeat_check;

typedef struct {
    uint8_t process;
    uint8_t state;
    uint64_t mono_ns;
} heartbeat_message;

/*
 * heartbeat_encode: the 16 bytes for one message. Returns 0, or -1 if
 * process or state is not a defined value (out is then unchanged).
 */
int heartbeat_encode(unsigned process, unsigned state, uint64_t mono_ns,
                     uint8_t out[HEARTBEAT_MESSAGE_BYTES]);

/*
 * heartbeat_decode: check one whole message against the child the pipe
 * belongs to. Fields are checked in byte order (magic, version, process,
 * state, reserved), so the first bad one is reported. *out is filled
 * only when the result is HEARTBEAT_VALID.
 */
heartbeat_check heartbeat_decode(const uint8_t in[HEARTBEAT_MESSAGE_BYTES],
                                 unsigned expected_process,
                                 heartbeat_message *out);

/* heartbeat_check_name: "valid", "bad_magic", ... for logs. */
const char *heartbeat_check_name(heartbeat_check check);

/* heartbeat_process_name: "light", "soil", "hub", or "unknown". */
const char *heartbeat_process_name(unsigned process);

/* heartbeat_state_name: "OK", "DEGRADED", or "unknown". */
const char *heartbeat_state_name(unsigned state);

/*
 * heartbeat_process_from_name: 1, 2 or 3 for "light", "soil" or "hub";
 * 0 for anything else.
 */
unsigned heartbeat_process_from_name(const char *name, size_t len);

/*
 * A reassembler for one pipe: bytes may arrive split across reads, or
 * several messages in one read.
 */
typedef struct {
    uint8_t buf[HEARTBEAT_MESSAGE_BYTES];
    size_t have;               /* bytes of the next message held */
    unsigned expected_process;
} heartbeat_reader;

/* Called once for every whole message, valid or not. */
typedef void (*heartbeat_on_message)(void *ctx, heartbeat_check check,
                                     const heartbeat_message *msg);

/* heartbeat_reader_init: an empty reader for one child. */
void heartbeat_reader_init(heartbeat_reader *r, unsigned expected_process);

/*
 * heartbeat_reader_feed: take len bytes in order; call on_message for
 * each message they complete (msg is NULL unless the check is VALID).
 * Leftover bytes are held for the next call.
 */
void heartbeat_reader_feed(heartbeat_reader *r, const uint8_t *data,
                           size_t len, heartbeat_on_message on_message,
                           void *ctx);

/*
 * heartbeat_reader_discard: the bytes of an unfinished message (0 if
 * none), which are dropped. Called at end-of-file, where a partial
 * message is discarded, logged and counted.
 */
size_t heartbeat_reader_discard(heartbeat_reader *r);

#endif
