#define _POSIX_C_SOURCE 200809L

#include "soak/event_tail.h"
#include "soak/proc_sample.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The real names, as plant-soak-recorder uses them. */
#define D (&soak_default_programs)

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the soak recorder's pure parsers: /proc text (proc_sample.h)
 * and cumulative event counts from text logs (event_tail.h). Every input
 * is a string written by the test in the format of proc(5) or of our own
 * hub and capture logs; none is a measurement.
 */

/* A /proc/PID/stat line of a sleeping process: utime 250, stime 50,
 * start time 12345 ticks after boot. */
#define STAT_SLEEPING \
    "4242 (plant-hub) S 1 4242 4242 0 -1 4194560 300 0 0 0 250 50 0 0 20 " \
    "0 1 0 12345 2797568 300 18446744073709551615 1 1 0 0 0 0 0 0 0 0 0 " \
    "0 17 2 0 0 0 0 0\n"

/* test_stat_ok: a normal line gives state, CPU ticks and start time. */
static void test_stat_ok(void)
{
    soak_proc_stat st;

    assert(soak_parse_stat(STAT_SLEEPING, strlen(STAT_SLEEPING), &st) == 0);
    assert(st.state == 'S');
    assert(st.utime_ticks == 250);
    assert(st.stime_ticks == 50);
    assert(st.start_ticks == 12345);
    assert(strcmp(st.comm, "plant-hub") == 0);
}

/* test_stat_odd_name: spaces and ')' in the name do not shift fields. */
static void test_stat_odd_name(void)
{
    const char *line =
        "7 (a) b) (c) Z 1 7 7 0 -1 0 0 0 0 0 3 4 0 0 20 0 1 0 99 0 0";
    soak_proc_stat st;

    assert(soak_parse_stat(line, strlen(line), &st) == 0);
    assert(st.state == 'Z');
    assert(st.utime_ticks == 3);
    assert(st.stime_ticks == 4);
    assert(st.start_ticks == 99);
    assert(strcmp(st.comm, "a) b) (c") == 0);
}

/* test_stat_bad: cut, empty, non-numeric and overflowing lines fail. */
static void test_stat_bad(void)
{
    static const char *const bad[] = {
        "",
        "4242",
        "4242 (plant-hub",
        "4242 (plant-hub) S 1 4242 4242 0 -1 0 0 0 0 0 250 50",   /* cut */
        "4242 (plant-hub) S 1 4242 4242 0 -1 0 0 0 0 0 x 50 0 0 20 0 1 0 "
        "12345 0",
        "4242 (plant-hub) S 1 4242 4242 0 -1 0 0 0 0 0 -2 50 0 0 20 0 1 0 "
        "12345 0",
        "4242 (plant-hub) S 1 4242 4242 0 -1 0 0 0 0 0 250 50 0 0 20 0 1 0 "
        "99999999999999999999999 0",
        "4242 (plant-hub)S 1",
        "4242 (plant-hub) SS 1 4242 4242 0 -1 0 0 0 0 0 250 50 0 0 20 0 1 0 "
        "12345 0",
    };
    soak_proc_stat st;
    size_t i;

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        assert(soak_parse_stat(bad[i], strlen(bad[i]), &st) == EINVAL);
    }
    /* Not NUL-terminated: the parser must stop at len. */
    {
        char buf[sizeof STAT_SLEEPING + 8];

        memcpy(buf, STAT_SLEEPING, sizeof STAT_SLEEPING - 1);
        memset(buf + sizeof STAT_SLEEPING - 1, 'x', 9);
        assert(soak_parse_stat(buf, 40, &st) == EINVAL);
    }
}

#define STATUS_TEXT \
    "Name:\tplant-hub\nState:\tS (sleeping)\nVmPeak:\t    2732 kB\n" \
    "VmHWM:\t    1300 kB\nVmRSS:\t    1196 kB\nThreads:\t1\n"

/* test_status_ok: VmRSS and VmHWM in kB; a prefix key does not match. */
static void test_status_ok(void)
{
    uint64_t kb = 0;

    assert(soak_parse_status_kb(STATUS_TEXT, strlen(STATUS_TEXT), "VmRSS",
                                &kb) == 0);
    assert(kb == 1196);
    assert(soak_parse_status_kb(STATUS_TEXT, strlen(STATUS_TEXT), "VmHWM",
                                &kb) == 0);
    assert(kb == 1300);
    assert(soak_parse_status_kb(STATUS_TEXT, strlen(STATUS_TEXT), "Vm",
                                &kb) == ENOENT);
}

/* test_status_missing_and_bad: a zombie has no VmRSS; bad lines fail. */
static void test_status_missing_and_bad(void)
{
    const char *zombie = "Name:\tplant-hub\nState:\tZ (zombie)\n";
    const char *no_unit = "VmRSS:\t 12\n";
    const char *no_digits = "VmRSS:\t  kB\n";
    const char *mb = "VmRSS:\t 12 MB\n";
    const char *huge = "VmRSS:\t 99999999999999999999999 kB\n";
    const char *last_no_newline = "Name:\tx\nVmRSS:\t 77 kB";
    uint64_t kb = 5;

    assert(soak_parse_status_kb(zombie, strlen(zombie), "VmRSS", &kb) ==
           ENOENT);
    assert(soak_parse_status_kb(no_unit, strlen(no_unit), "VmRSS", &kb) ==
           EINVAL);
    assert(soak_parse_status_kb(no_digits, strlen(no_digits), "VmRSS",
                                &kb) == EINVAL);
    assert(soak_parse_status_kb(mb, strlen(mb), "VmRSS", &kb) == EINVAL);
    assert(soak_parse_status_kb(huge, strlen(huge), "VmRSS", &kb) ==
           EINVAL);
    assert(soak_parse_status_kb(last_no_newline, strlen(last_no_newline),
                                "VmRSS", &kb) == 0);
    assert(kb == 77);
}

/* test_classify: roles from argv; paths, other programs and empty. */
static void test_classify(void)
{
    static const char hub[] = "/home/pi/pm/build/plant-hub\0--data-dir\0d";
    static const char light[] =
        "./build/plant-capture\0--sensor\0light\0--hub-socket\0s";
    static const char soil[] = "plant-capture\0--bus\0001\0--sensor\0soil";
    static const char sup[] = "build/plant-supervisor";
    static const char no_sensor[] = "plant-capture\0--bus\0001";
    static const char glued[] = "plant-capture\0--sensor=light";
    static const char cut[] = "plant-capture\0--sensor";
    static const char longer_opt[] = "plant-capture\0--sensors\0light";
    static const char other[] = "/usr/bin/plant-hubber\0x";
    static const char shell[] = "sh\0-c\0plant-hub --data-dir d";
    static const char recorder[] = "plant-soak-recorder\0--out-dir\0o";

    assert(soak_classify_cmdline(hub, sizeof hub, D) == SOAK_ROLE_HUB);
    assert(soak_classify_cmdline(light, sizeof light, D) == SOAK_ROLE_LIGHT);
    assert(soak_classify_cmdline(soil, sizeof soil, D) == SOAK_ROLE_SOIL);
    /* the kernel may leave off the last NUL */
    assert(soak_classify_cmdline(soil, sizeof soil - 1, D) == SOAK_ROLE_SOIL);
    assert(soak_classify_cmdline(sup, sizeof sup, D) == SOAK_ROLE_SUPERVISOR);
    assert(soak_classify_cmdline(no_sensor, sizeof no_sensor, D) ==
           SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(glued, sizeof glued, D) == SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(cut, sizeof cut, D) == SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(longer_opt, sizeof longer_opt, D) ==
           SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(other, sizeof other, D) == SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(shell, sizeof shell, D) == SOAK_ROLE_NONE);
    assert(soak_classify_cmdline(recorder, sizeof recorder, D) ==
           SOAK_ROLE_NONE);
    assert(soak_classify_cmdline("", 0, D) == SOAK_ROLE_NONE);
    assert(soak_comm_is_ours("plant-hub", D));
    assert(soak_comm_is_ours("plant-capture", D));
    assert(soak_comm_is_ours("plant-superviso", D));   /* cut to 15 bytes */
    assert(!soak_comm_is_ours("bash", D));
    /* other names: the defaults are then not ours */
    {
        static const soak_programs test_names = {
            "soaktest-hub", "soaktest-cap", "soaktest-sup"
        };
        static const char t_hub[] = "/x/soaktest-hub\0a";
        static const char t_soil[] = "soaktest-cap\0--sensor\0soil";

        assert(soak_classify_cmdline(t_hub, sizeof t_hub, &test_names) ==
               SOAK_ROLE_HUB);
        assert(soak_classify_cmdline(t_soil, sizeof t_soil, &test_names) ==
               SOAK_ROLE_SOIL);
        assert(soak_classify_cmdline(hub, sizeof hub, &test_names) ==
               SOAK_ROLE_NONE);
        assert(!soak_comm_is_ours("plant-hub", &test_names));
    }
    assert(strcmp(soak_role_name(SOAK_ROLE_LIGHT), "light") == 0);
    assert(strcmp(soak_role_name(SOAK_ROLE_NONE), "none") == 0);
}

/* feed: a whole string. */
static void feed(soak_tail *t, const char *s)
{
    soak_tail_feed(t, s, strlen(s));
}

/* test_tail_lines: events, labels and lines split across reads. */
static void test_tail_lines(void)
{
    soak_tail t;

    soak_tail_init(&t, SOAK_SOURCE_HUB);
    feed(&t, "LIVE proc=hub event=accepted mono_ns=1 conn=1\n"
             "LIVE proc=hub event=acc");
    assert(t.lines == 1);
    assert(soak_tail_event_lines(&t, "accepted") == 1);
    feed(&t, "epted mono_ns=2\nSIMULATED proc=hub event=store_sync x=1\n");
    assert(t.lines == 3);
    assert(soak_tail_event_lines(&t, "accepted") == 2);
    assert(soak_tail_event_lines(&t, "store_sync") == 1);
    assert(soak_tail_event_lines(&t, "missing") == 0);
    assert(t.live_lines == 2 && t.simulated_lines == 1);
    feed(&t, "warning: no label event=x\nLIVE proc=hub no event here\n"
             "LIVE proc=hub event=\nLIVE proc=hub event=Bad\n\n");
    assert(t.lines == 8);
    assert(t.unlabeled_lines == 2);   /* the warning and the empty line */
    assert(soak_tail_event_lines(&t, "x") == 1);
    assert(t.no_event_lines == 4);
    assert(t.offset_bytes > 0);
    /* "LIVEX" is not the LIVE label */
    feed(&t, "LIVEX event=y\n");
    assert(t.unlabeled_lines == 3);
}

/* test_tail_long_lines: a line over the cap is counted, not parsed. */
static void test_tail_long_lines(void)
{
    static char big[SOAK_TAIL_LINE_CAP * 2 + 64];
    soak_tail t;

    soak_tail_init(&t, SOAK_SOURCE_LIGHT);
    memset(big, 'a', sizeof big - 1);
    memcpy(big, "LIVE sensor=light event=sample ", 31);
    big[sizeof big - 1] = '\0';
    feed(&t, big);
    assert(t.lines == 0);
    feed(&t, big);                         /* still the same line */
    feed(&t, "\nLIVE sensor=light event=sample\n");
    assert(t.lines == 2);
    assert(t.long_lines == 1);
    assert(soak_tail_event_lines(&t, "sample") == 1);
    /* exactly cap-1 bytes plus newline still fits */
    {
        static char fit[SOAK_TAIL_LINE_CAP + 1];

        memset(fit, 'b', SOAK_TAIL_LINE_CAP - 1);
        memcpy(fit, "LIVE event=fit ", 15);
        fit[SOAK_TAIL_LINE_CAP - 1] = '\n';
        soak_tail_feed(&t, fit, SOAK_TAIL_LINE_CAP);
        assert(soak_tail_event_lines(&t, "fit") == 1);
        assert(t.long_lines == 1);
        /* one byte more (cap bytes before the newline) is long */
        fit[SOAK_TAIL_LINE_CAP - 1] = 'b';
        fit[SOAK_TAIL_LINE_CAP] = '\n';
        soak_tail_feed(&t, fit, SOAK_TAIL_LINE_CAP + 1);
        assert(soak_tail_event_lines(&t, "fit") == 1);
        assert(t.long_lines == 2);
    }
}

/* test_tail_table_full: new names past the table are counted as other. */
static void test_tail_table_full(void)
{
    soak_tail t;
    char line[64];
    int i;

    soak_tail_init(&t, SOAK_SOURCE_SOIL);
    for (i = 0; i < SOAK_TAIL_EVENT_MAX + 3; i++) {
        (void)snprintf(line, sizeof line, "LIVE event=e%d\n", i);
        feed(&t, line);
    }
    feed(&t, "LIVE event=e0\n");
    assert(t.n_events == SOAK_TAIL_EVENT_MAX);
    assert(t.other_event_lines == 3);
    assert(soak_tail_event_lines(&t, "e0") == 2);
    /* a name that does not fit the name buffer is not an event name */
    feed(&t, "LIVE event=abcdefghijklmnopqrstuvwxyz0123456789\n");
    assert(t.no_event_lines == 1);
}

/* test_tail_truncated: totals stay; the held partial line is dropped. */
static void test_tail_truncated(void)
{
    soak_tail t;

    soak_tail_init(&t, SOAK_SOURCE_HUB);
    feed(&t, "LIVE event=a\nLIVE event=b");
    soak_tail_truncated(&t);
    assert(t.offset_bytes == 0);
    assert(t.truncations == 1);
    feed(&t, "LIVE event=c\n");
    assert(soak_tail_event_lines(&t, "a") == 1);
    assert(soak_tail_event_lines(&t, "b") == 0);
    assert(soak_tail_event_lines(&t, "c") == 1);
}

/* hub_counts_line: a hub heartbeat line with the given counters. */
static void hub_counts_line(soak_tail *t, const char *event,
                            unsigned light_received, unsigned soil_received)
{
    char line[512];

    (void)snprintf(line, sizeof line,
                   "LIVE proc=hub event=%s mono_ns=9 connections=2 "
                   "next_sequence=40 buffered=3 stored_through=36 "
                   "light_received=%u light_accepted=%u light_rejected=0 "
                   "light_partial=0 soil_received=%u soil_accepted=%u "
                   "soil_rejected=0 soil_partial=0 unknown_received=0 "
                   "unknown_rejected=0 unknown_partial=0\n",
                   event, light_received, light_received, soil_received,
                   soil_received);
    feed(t, line);
}

/* counter_index: the index of a named counter of the source. */
static size_t counter_index(soak_source s, const char *name)
{
    size_t i;

    for (i = 0; i < soak_tail_counter_count(s); i++) {
        if (strcmp(soak_tail_counter_name(s, i), name) == 0) {
            return i;
        }
    }
    assert(!"no such counter");
    return 0;
}

/* test_hub_counters_across_restarts: last values of each run add up. */
static void test_hub_counters_across_restarts(void)
{
    soak_tail t;
    size_t lr = counter_index(SOAK_SOURCE_HUB, "light_received");
    size_t sr = counter_index(SOAK_SOURCE_HUB, "soil_received");

    soak_tail_init(&t, SOAK_SOURCE_HUB);
    feed(&t, "LIVE proc=hub event=store_open mono_ns=1 dir=d\n");
    hub_counts_line(&t, "heartbeat", 0, 0);
    hub_counts_line(&t, "heartbeat", 10, 2);
    hub_counts_line(&t, "final_counts", 12, 3);
    assert(t.runs == 1);
    assert(soak_tail_counter_total(&t, lr) == 12);
    /* restart: the hub's counters start again at 0 */
    feed(&t, "LIVE proc=hub event=store_recovery mono_ns=1\n"
             "LIVE proc=hub event=store_open mono_ns=1 dir=d\n");
    hub_counts_line(&t, "heartbeat", 0, 0);
    hub_counts_line(&t, "heartbeat", 5, 1);
    assert(t.runs == 2);
    assert(t.unexpected_resets == 0);
    assert(soak_tail_counter_total(&t, lr) == 17);
    assert(soak_tail_counter_total(&t, sr) == 4);
    assert(soak_tail_counters_valid(&t));
    /* a drop with no start event: not banked (two writers would be
     * counted twice), and the totals are marked not valid */
    hub_counts_line(&t, "heartbeat", 1, 0);
    assert(t.unexpected_resets == 1);
    assert(!soak_tail_counters_valid(&t));
    assert(soak_tail_counter_total(&t, lr) == 13);
    assert(soak_tail_counter_total(&t, sr) == 3);
    /* a gauge (buffered) going down is not a reset: only counters */
    assert(t.counter_lines == 6);
    /* a counters line missing a key: counted, values kept */
    feed(&t, "LIVE proc=hub event=heartbeat light_received=9\n");
    assert(t.missing_counter_values > 0);
    assert(soak_tail_counter_total(&t, lr) == 21);
}

/* test_two_writers: two capture processes interleaving in one log (the
 * review's case) must not be summed as if they were restarts. */
static void test_two_writers(void)
{
    soak_tail t;
    size_t sampled = counter_index(SOAK_SOURCE_LIGHT, "sampled");
    static const unsigned values[] = { 10, 3, 11, 4, 12, 5 };
    char line[256];
    size_t i;

    soak_tail_init(&t, SOAK_SOURCE_LIGHT);
    feed(&t, "LIVE sensor=light event=hub_sink_open x=1\n"
             "LIVE sensor=light event=hub_sink_open x=1\n");
    for (i = 0; i < sizeof values / sizeof values[0]; i++) {
        (void)snprintf(line, sizeof line, "LIVE sensor=light "
                       "event=hub_counts sampled=%u socket_accepted=0 "
                       "dropped=0 connects=1 connect_failures=0 resends=0\n",
                       values[i]);
        feed(&t, line);
    }
    assert(t.unexpected_resets == 3);
    assert(!soak_tail_counters_valid(&t));
    /* never more than the two writers' last values together */
    assert(soak_tail_counter_total(&t, sampled) <= 12 + 5);

    /* a duplicate process seen by the recorder also marks them */
    soak_tail_init(&t, SOAK_SOURCE_LIGHT);
    assert(soak_tail_counters_valid(&t));
    soak_tail_mark_duplicate(&t);
    assert(!soak_tail_counters_valid(&t));
    assert(t.duplicate_writers == 1);
}

/* test_capture_counters: capture's hub_counts lines and its start event. */
static void test_capture_counters(void)
{
    soak_tail t;
    size_t sampled = counter_index(SOAK_SOURCE_LIGHT, "sampled");
    size_t dropped = counter_index(SOAK_SOURCE_LIGHT, "dropped");

    soak_tail_init(&t, SOAK_SOURCE_LIGHT);
    feed(&t, "LIVE sensor=light event=hub_sink_open transport=hub-socket "
             "mono_ns=1 path=s\n"
             "LIVE sensor=light event=hub_counts transport=hub-socket "
             "mono_ns=2 reason=period sampled=6 socket_accepted=5 dropped=1 "
             "connected=1 connects=1 connect_failures=0 resends=0\n"
             "LIVE sensor=light event=heartbeat tick=7 attempts=9\n");
    assert(t.runs == 1);
    assert(t.counter_lines == 1);     /* capture heartbeat is not one */
    assert(soak_tail_counter_total(&t, sampled) == 6);
    assert(soak_tail_counter_total(&t, dropped) == 1);
    assert(soak_tail_counter_count(SOAK_SOURCE_SOIL) ==
           soak_tail_counter_count(SOAK_SOURCE_LIGHT));
}

/* main: run every test. */
int main(void)
{
    test_stat_ok();
    test_stat_odd_name();
    test_stat_bad();
    test_status_ok();
    test_status_missing_and_bad();
    test_classify();
    test_tail_lines();
    test_tail_long_lines();
    test_tail_table_full();
    test_tail_truncated();
    test_hub_counters_across_restarts();
    test_capture_counters();
    test_two_writers();
    puts("soak parser tests passed (test-written /proc text and log "
         "lines; no process or sensor)");
    return 0;
}
