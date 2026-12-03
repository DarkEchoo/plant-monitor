#ifndef SOAK_KV_H
#define SOAK_KV_H

#include <stddef.h>
#include <stdint.h>

/*
 * Reading our key=value text log lines ("<LABEL> proc=hub event=x
 * key=value ..."), shared by the soak recorder (soak/event_tail.h) and the
 * soak report (soak/report.h) so both read a line the same way. A line is
 * (text, len) without its newline and needs no NUL.
 *
 * A key matches only as a whole word: " key=" or "key=" at the start of
 * the line. A value ends at the next space, so a quoted value with spaces
 * (errno_text="No such file") is cut at its first space; no caller reads
 * those.
 */

#define SOAK_KV_EVENT_CAP 32   /* longest event name + NUL */

typedef enum soak_kv_result {
    SOAK_KV_OK = 0,
    SOAK_KV_ABSENT,           /* no such key */
    SOAK_KV_INVALID           /* the key is there but not a number ("none") */
} soak_kv_result;

typedef enum soak_kv_label {
    SOAK_KV_LABEL_NONE = 0,   /* neither */
    SOAK_KV_LABEL_LIVE,
    SOAK_KV_LABEL_SIMULATED
} soak_kv_label;

/* soak_kv_find: the value of key as [*val, *val + *val_len). 1 if found. */
int soak_kv_find(const char *line, size_t len, const char *key,
                 const char **val, size_t *val_len);

/* soak_kv_u64: a decimal value (digits only, no overflow). */
soak_kv_result soak_kv_u64(const char *line, size_t len, const char *key,
                           uint64_t *out);

/* soak_kv_is: 1 if key is present and its value is exactly value. */
int soak_kv_is(const char *line, size_t len, const char *key,
               const char *value);

/* soak_kv_copy: the value into out (cut to cap - 1 bytes); 1 if found. */
int soak_kv_copy(const char *line, size_t len, const char *key, char *out,
                 size_t cap);

/*
 * soak_kv_event: the event=<name> of the line into name. A name is 1 to
 * SOAK_KV_EVENT_CAP - 1 bytes of [a-z0-9_]. Returns 1 if valid.
 */
int soak_kv_event(const char *line, size_t len,
                  char name[SOAK_KV_EVENT_CAP]);

/* soak_kv_label_of: the first word, LIVE or SIMULATED, or NONE. */
soak_kv_label soak_kv_label_of(const char *line, size_t len);

/* soak_kv_parse_u64: [p, end) as decimal digits only; 1 if valid. */
int soak_kv_parse_u64(const char *p, const char *end, uint64_t *out);

#endif
