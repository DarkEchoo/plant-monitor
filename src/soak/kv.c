/*
 * src/soak/kv.c: key=value lookups in one text-log line: whole-word key
 * match, value up to the next space, integer parsing with overflow checks.
 * Pure.
 */

#include "soak/kv.h"

#include <string.h>

/* word_is: the line starts with word followed by a space or its end. */
static int word_is(const char *line, size_t len, const char *word)
{
    size_t n = strlen(word);

    return len >= n && memcmp(line, word, n) == 0 &&
           (len == n || line[n] == ' ');
}

/* soak_kv_find: see kv.h. */
int soak_kv_find(const char *line, size_t len, const char *key,
                 const char **val, size_t *val_len)
{
    size_t key_len = strlen(key);
    size_t i;

    for (i = 0; i + key_len < len; i++) {
        if ((i == 0 || line[i - 1] == ' ') &&
            memcmp(line + i, key, key_len) == 0 && line[i + key_len] == '=') {
            const char *v = line + i + key_len + 1;
            const char *e = v;

            while (e < line + len && *e != ' ') {
                e++;
            }
            *val = v;
            *val_len = (size_t)(e - v);
            return 1;
        }
    }
    return 0;
}

/* soak_kv_parse_u64: see kv.h. */
int soak_kv_parse_u64(const char *p, const char *end, uint64_t *out)
{
    uint64_t v = 0;

    if (p >= end) {
        return 0;
    }
    for (; p < end; p++) {
        unsigned d;

        if (*p < '0' || *p > '9') {
            return 0;
        }
        d = (unsigned)(*p - '0');
        if (v > (UINT64_MAX - d) / 10) {
            return 0;
        }
        v = v * 10 + d;
    }
    *out = v;
    return 1;
}

/* soak_kv_u64: see kv.h. */
soak_kv_result soak_kv_u64(const char *line, size_t len, const char *key,
                           uint64_t *out)
{
    const char *v;
    size_t n;

    if (!soak_kv_find(line, len, key, &v, &n)) {
        return SOAK_KV_ABSENT;
    }
    return soak_kv_parse_u64(v, v + n, out) ? SOAK_KV_OK : SOAK_KV_INVALID;
}

/* soak_kv_is: see kv.h. */
int soak_kv_is(const char *line, size_t len, const char *key,
               const char *value)
{
    const char *v;
    size_t n;

    return soak_kv_find(line, len, key, &v, &n) && n == strlen(value) &&
           memcmp(v, value, n) == 0;
}

/* soak_kv_copy: see kv.h. */
int soak_kv_copy(const char *line, size_t len, const char *key, char *out,
                 size_t cap)
{
    const char *v;
    size_t n;

    if (cap == 0 || !soak_kv_find(line, len, key, &v, &n)) {
        return 0;
    }
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, v, n);
    out[n] = '\0';
    return 1;
}

/* soak_kv_event: see kv.h. */
int soak_kv_event(const char *line, size_t len,
                  char name[SOAK_KV_EVENT_CAP])
{
    const char *v;
    size_t n;
    size_t i;

    if (!soak_kv_find(line, len, "event", &v, &n) || n == 0 ||
        n >= SOAK_KV_EVENT_CAP) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!((v[i] >= 'a' && v[i] <= 'z') || (v[i] >= '0' && v[i] <= '9') ||
              v[i] == '_')) {
            return 0;
        }
    }
    memcpy(name, v, n);
    name[n] = '\0';
    return 1;
}

/* soak_kv_label_of: see kv.h. */
soak_kv_label soak_kv_label_of(const char *line, size_t len)
{
    if (word_is(line, len, "LIVE")) {
        return SOAK_KV_LABEL_LIVE;
    }
    if (word_is(line, len, "SIMULATED")) {
        return SOAK_KV_LABEL_SIMULATED;
    }
    return SOAK_KV_LABEL_NONE;
}
