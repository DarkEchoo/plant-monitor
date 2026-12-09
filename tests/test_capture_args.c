#include "sensors/capture.h"
#include "sensors/capture_args.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the capture program's options. No device, clock or bus is
 * used; parsing only.
 */

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static char last_err[512];   /* the error text of the last parse() or
                                parse_output() */

/* parse: run the parser on a NULL-terminated list; keep its error text. */
static capture_args_result parse(char *const *args, capture_config *cfg,
                                 long *err_bytes)
{
    char *argv[20];
    int argc = 0;
    FILE *err = tmpfile();
    capture_args_result r;
    size_t n;

    assert(err != NULL);
    argv[argc++] = "capture";
    while (*args != NULL) {
        assert(argc < (int)COUNT_OF(argv) - 1);
        argv[argc++] = *args++;
    }
    argv[argc] = NULL;
    r = capture_parse_args(argc, argv, cfg, err);
    assert(fflush(err) == 0);
    *err_bytes = ftell(err);
    rewind(err);
    n = fread(last_err, 1, sizeof last_err - 1, err);
    assert(!ferror(err));
    last_err[n] = '\0';
    assert(fclose(err) == 0);
    return r;
}

/* same_config: every field equal (padding bytes are not compared). */
static int same_config(const capture_config *a, const capture_config *b)
{
    return a->sensor == b->sensor && a->bus_number == b->bus_number &&
           a->address_7bit == b->address_7bit &&
           a->tick_period_ns == b->tick_period_ns &&
           a->sample_every_ticks == b->sample_every_ticks &&
           a->backoff_cap_periods == b->backoff_cap_periods &&
           a->reinit_after_transport_failure ==
               b->reinit_after_transport_failure &&
           a->reinit_after_rejections == b->reinit_after_rejections &&
           a->first_sequence == b->first_sequence;
}

/*
 * test_defaults: with only the required options, each sensor gets its
 * default address and every proposed value.
 */
static void test_defaults(void)
{
    static char *const light[] = {"--sensor", "light", "--bus", "1", NULL};
    static char *const soil[] = {"--bus", "3", "--sensor", "soil", NULL};
    capture_config cfg;
    capture_config want;
    long err_bytes;

    assert(parse(light, &cfg, &err_bytes) == CAPTURE_ARGS_RUN);
    capture_config_proposed(&want, CAPTURE_SENSOR_LIGHT, 1, 0x23);
    assert(same_config(&cfg, &want) && err_bytes == 0);

    assert(parse(soil, &cfg, &err_bytes) == CAPTURE_ARGS_RUN);
    capture_config_proposed(&want, CAPTURE_SENSOR_SOIL, 3, 0x36);
    assert(same_config(&cfg, &want) && cfg.sample_every_ticks == 6);
}

/* test_overrides: address, tick and interval options, at their limits. */
static void test_overrides(void)
{
    static char *const light[] = {
        "--sensor", "light", "--bus", "0", "--addr", "0x5c",
        "--tick-ms", "100", "--every", "1000", NULL
    };
    static char *const soil[] = {
        "--sensor", "soil", "--bus", "4294967295", "--addr", "57",
        "--tick-ms", "3600000", "--every", "1", NULL
    };
    capture_config cfg;
    long err_bytes;

    assert(parse(light, &cfg, &err_bytes) == CAPTURE_ARGS_RUN);
    assert(cfg.sensor == CAPTURE_SENSOR_LIGHT && cfg.bus_number == 0);
    assert(cfg.address_7bit == 0x5c && err_bytes == 0);
    assert(cfg.tick_period_ns == INT64_C(100000000));
    assert(cfg.sample_every_ticks == 1000);
    assert(cfg.backoff_cap_periods == CAPTURE_PROPOSED_BACKOFF_CAP_PERIODS);

    assert(parse(soil, &cfg, &err_bytes) == CAPTURE_ARGS_RUN);
    assert(cfg.sensor == CAPTURE_SENSOR_SOIL &&
           cfg.bus_number == 4294967295u);
    assert(cfg.address_7bit == 0x39);
    assert(cfg.tick_period_ns == INT64_C(3600000000000));
    assert(cfg.sample_every_ticks == 1);
}

/*
 * test_address_forms: hex with 0x or 0X, decimal, and a leading 0 read as
 * decimal (never octal: "035" is 35 = 0x23).
 */
static void test_address_forms(void)
{
    static const struct {
        const char *sensor;
        const char *addr;
        uint8_t want;
    } cases[] = {
        {"light", "035", 0x23}, {"light", "0X5C", 0x5c},
        {"light", "92", 0x5c}, {"soil", "0x37", 0x37},
        {"soil", "0x0039", 0x39}, {"soil", "054", 0x36},
    };
    size_t i;

    for (i = 0; i < COUNT_OF(cases); i++) {
        char *const args[] = {
            "--sensor", (char *)cases[i].sensor, "--bus", "1",
            "--addr", (char *)cases[i].addr, NULL
        };
        capture_config cfg;
        long err_bytes;

        assert(parse(args, &cfg, &err_bytes) == CAPTURE_ARGS_RUN);
        assert(cfg.address_7bit == cases[i].want && err_bytes == 0);
    }
}

/* test_help: --help wins wherever it appears after valid options. */
static void test_help(void)
{
    static char *const alone[] = {"--help", NULL};
    static char *const late[] = {"--sensor", "soil", "--help", NULL};
    capture_config cfg;
    long err_bytes;

    assert(parse(alone, &cfg, &err_bytes) == CAPTURE_ARGS_HELP);
    assert(parse(late, &cfg, &err_bytes) == CAPTURE_ARGS_HELP);
}

/*
 * test_rejects: each bad list is an error with a message, and *cfg is
 * untouched. There is no default sensor and no default bus.
 */
static void test_rejects(void)
{
    /* Boundary values, one past each documented limit (capture_args.h):
     * bus 4294967296 is UINT_MAX + 1; soil address 0x3a is one past 0x39;
     * --tick-ms 99 and 3600001 are just outside 100-3600000; --every 1001
     * is past 1000; 0x80 is not a 7-bit address. "+1", " 2" and "-2" check
     * that strtoul's sign and space handling is refused. */
    static char *const none[] = {NULL};
    static char *const no_sensor[] = {"--bus", "1", NULL};
    static char *const no_bus[] = {"--sensor", "light", NULL};
    static char *const bad_sensor[] = {"--sensor", "Light", "--bus", "1",
                                       NULL};
    static char *const no_value[] = {"--sensor", "light", "--bus", NULL};
    static char *const bad_bus[] = {"--sensor", "light", "--bus", "1x",
                                    NULL};
    static char *const neg_bus[] = {"--sensor", "light", "--bus", "-1",
                                    NULL};
    static char *const big_bus[] = {"--sensor", "light", "--bus",
                                    "4294967296", NULL};
    static char *const plus_bus[] = {"--sensor", "light", "--bus", "+1",
                                     NULL};
    static char *const space_every[] = {"--sensor", "light", "--bus", "1",
                                        "--every", " 2", NULL};
    static char *const light_addr[] = {"--sensor", "light", "--bus", "1",
                                       "--addr", "0x36", NULL};
    static char *const soil_addr[] = {"--sensor", "soil", "--bus", "1",
                                      "--addr", "0x23", NULL};
    static char *const soil_high[] = {"--sensor", "soil", "--bus", "1",
                                      "--addr", "0x3a", NULL};
    static char *const tick_low[] = {"--sensor", "light", "--bus", "1",
                                     "--tick-ms", "99", NULL};
    static char *const tick_high[] = {"--sensor", "light", "--bus", "1",
                                      "--tick-ms", "3600001", NULL};
    static char *const every_zero[] = {"--sensor", "light", "--bus", "1",
                                       "--every", "0", NULL};
    static char *const every_high[] = {"--sensor", "light", "--bus", "1",
                                       "--every", "1001", NULL};
    static char *const twice[] = {"--sensor", "light", "--sensor", "soil",
                                  "--bus", "1", NULL};
    static char *const unknown[] = {"--sensor", "light", "--bus", "1",
                                    "--rate", "5", NULL};
    static char *const equals[] = {"--sensor=light", "--bus", "1", NULL};
    static char *const positional[] = {"--sensor", "light", "--bus", "1",
                                       "extra", NULL};
    static char *const bare_hex[] = {"--sensor", "light", "--bus", "1",
                                     "--addr", "0x", NULL};
    static char *const hex_junk[] = {"--sensor", "light", "--bus", "1",
                                     "--addr", "0x2g", NULL};
    static char *const hex_wide[] = {"--sensor", "soil", "--bus", "1",
                                     "--addr", "0x80", NULL};
    static char *const plus_tick[] = {"--sensor", "light", "--bus", "1",
                                      "--tick-ms", "+500", NULL};
    static char *const neg_every[] = {"--sensor", "light", "--bus", "1",
                                      "--every", "-2", NULL};
    static char *const empty_tick[] = {"--sensor", "light", "--bus", "1",
                                       "--tick-ms", "", NULL};
    static char *const addr_last[] = {"--sensor", "light", "--bus", "1",
                                      "--addr", NULL};
    static char *const *const cases[] = {
        none, no_sensor, no_bus, bad_sensor, no_value, bad_bus, neg_bus,
        big_bus, plus_bus, space_every, light_addr, soil_addr, soil_high,
        tick_low, tick_high, every_zero, every_high, twice, unknown,
        equals, positional, bare_hex, hex_junk, hex_wide, plus_tick,
        neg_every, empty_tick, addr_last
    };
    size_t i;

    for (i = 0; i < COUNT_OF(cases); i++) {
        capture_config cfg;
        capture_config before;
        long err_bytes;

        memset(&cfg, 0x5a, sizeof cfg);
        before = cfg;
        assert(parse(cases[i], &cfg, &err_bytes) == CAPTURE_ARGS_ERROR);
        assert(err_bytes > 0);
        assert(memcmp(&cfg, &before, sizeof cfg) == 0);
    }
}

/*
 * test_option_as_value: an option where a value belongs is reported as a
 * missing value, not misread as the value ("--sensor --bus 1").
 */
static void test_option_as_value(void)
{
    static char *const args[] = {"--sensor", "--bus", "1", NULL};
    capture_config cfg;
    long err_bytes;

    assert(parse(args, &cfg, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "--sensor needs a value") != NULL);
}

/* test_usage_text: the help names the required options and proposals. */
static void test_usage_text(void)
{
    char out[4096];
    FILE *f = tmpfile();
    size_t n;

    assert(f != NULL);
    capture_usage(f, "capture");
    rewind(f);
    n = fread(out, 1, sizeof out - 1, f);
    assert(!ferror(f) && n < sizeof out - 1);
    out[n] = '\0';
    assert(fclose(f) == 0);
    assert(strstr(out, "usage: capture --sensor light|soil --bus N") != NULL);
    assert(strstr(out, "--bus is required") != NULL);
    assert(strstr(out, "PROPOSED") != NULL);
    assert(strstr(out, "Exit status: 0") != NULL);
    assert(strstr(out, "hex only for --addr") != NULL);
    assert(strstr(out, "--store-dir DIR") != NULL);
    assert(strstr(out, "TEMPORARY per-sensor") != NULL);
    assert(strstr(out, "--hub-socket PATH") != NULL);
    assert(strstr(out, "[--heartbeat-fd N]") != NULL);
    assert(strstr(out, "--heartbeat-fd 3 for a NAME:hb=light|soil") != NULL);
    assert(strstr(out, "--tick-ms is at most 20000") != NULL);
}

/* parse_store: capture_parse_args_store on a NULL-terminated list. */
static capture_args_result parse_store(char *const *args, capture_config *cfg,
                                       const char **store_dir,
                                       long *err_bytes)
{
    char *argv[20];
    int argc = 0;
    FILE *err = tmpfile();
    capture_args_result r;

    assert(err != NULL);
    argv[argc++] = "plant-capture";
    while (*args != NULL) {
        assert(argc < (int)COUNT_OF(argv) - 1);
        argv[argc++] = *args++;
    }
    argv[argc] = NULL;
    r = capture_parse_args_store(argc, argv, cfg, store_dir, err);
    assert(fflush(err) == 0);
    *err_bytes = ftell(err);
    assert(fclose(err) == 0);
    return r;
}

/*
 * test_store_dir: the store parser requires a non-empty --store-dir and
 * otherwise parses exactly as capture_parse_args; the plain parser still
 * rejects --store-dir as unknown.
 */
static void test_store_dir(void)
{
    static char *const ok[] = {"--sensor", "soil", "--bus", "1",
                               "--store-dir", "store/soil", NULL};
    static char *const missing[] = {"--sensor", "soil", "--bus", "1", NULL};
    static char *const empty[] = {"--sensor", "soil", "--bus", "1",
                                  "--store-dir", "", NULL};
    static char *const twice[] = {"--store-dir", "a", "--sensor", "soil",
                                  "--bus", "1", "--store-dir", "b", NULL};
    static char *const no_value[] = {"--sensor", "soil", "--bus", "1",
                                     "--store-dir", NULL};
    static char *const bad_bus[] = {"--sensor", "soil", "--bus", "x",
                                    "--store-dir", "a", NULL};
    static char *const *const bad[] = {missing, empty, twice, no_value,
                                       bad_bus};
    static char *const help[] = {"--help", NULL};
    capture_config cfg;
    capture_config want;
    const char *dir = NULL;
    long err_bytes;
    size_t i;

    assert(parse_store(ok, &cfg, &dir, &err_bytes) == CAPTURE_ARGS_RUN);
    capture_config_proposed(&want, CAPTURE_SENSOR_SOIL, 1, 0x36);
    assert(same_config(&cfg, &want) && err_bytes == 0);
    assert(dir != NULL && strcmp(dir, "store/soil") == 0);

    for (i = 0; i < COUNT_OF(bad); i++) {
        capture_config before;
        const char *sentinel = "untouched";

        memset(&cfg, 0x5a, sizeof cfg);
        before = cfg;
        dir = sentinel;
        assert(parse_store(bad[i], &cfg, &dir, &err_bytes) ==
               CAPTURE_ARGS_ERROR);
        assert(err_bytes > 0);
        assert(memcmp(&cfg, &before, sizeof cfg) == 0 && dir == sentinel);
    }
    assert(parse_store(help, &cfg, &dir, &err_bytes) == CAPTURE_ARGS_HELP);

    /* The plain parser is unchanged: --store-dir is unknown there. */
    assert(parse(ok, &cfg, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "unknown argument '--store-dir'") != NULL);
}

/* parse_output: capture_parse_args_output on a NULL-terminated list. */
static capture_args_result parse_output(char *const *args,
                                        capture_config *cfg,
                                        capture_output *out, long *err_bytes)
{
    char *argv[20];
    int argc = 0;
    FILE *err = tmpfile();
    capture_args_result r;

    assert(err != NULL);
    argv[argc++] = "plant-capture";
    while (*args != NULL) {
        assert(argc < (int)COUNT_OF(argv) - 1);
        argv[argc++] = *args++;
    }
    argv[argc] = NULL;
    r = capture_parse_args_output(argc, argv, cfg, out, err);
    assert(fflush(err) == 0);
    *err_bytes = ftell(err);
    {
        size_t n;

        rewind(err);
        n = fread(last_err, 1, sizeof last_err - 1, err);
        last_err[n] = '\0';
    }
    assert(fclose(err) == 0);
    return r;
}

/*
 * test_output: plant-capture's parser takes exactly one output, either
 * --hub-socket PATH or --store-dir DIR, and otherwise parses exactly as
 * capture_parse_args. The other two parsers still reject --hub-socket.
 */
static void test_output(void)
{
    static char *const hub[] = {"--sensor", "light", "--bus", "1",
                                "--hub-socket", "/run/plant/hub.sock", NULL};
    static char *const store[] = {"--sensor", "soil", "--bus", "1",
                                  "--store-dir", "store/soil", NULL};
    static char *const neither[] = {"--sensor", "soil", "--bus", "1", NULL};
    static char *const both[] = {"--sensor", "soil", "--bus", "1",
                                 "--store-dir", "a", "--hub-socket", "b",
                                 NULL};
    static char *const empty[] = {"--sensor", "soil", "--bus", "1",
                                  "--hub-socket", "", NULL};
    static char *const twice[] = {"--hub-socket", "a", "--sensor", "soil",
                                  "--bus", "1", "--hub-socket", "b", NULL};
    static char *const no_value[] = {"--sensor", "soil", "--bus", "1",
                                     "--hub-socket", NULL};
    static char *const bad_bus[] = {"--sensor", "soil", "--bus", "x",
                                    "--hub-socket", "a", NULL};
    static char *const *const bad[] = {neither, both, empty, twice,
                                       no_value, bad_bus};
    static char *const help[] = {"--help", NULL};
    capture_config cfg;
    capture_config want;
    capture_output out;
    const char *dir = NULL;
    long err_bytes;
    size_t i;

    assert(parse_output(hub, &cfg, &out, &err_bytes) == CAPTURE_ARGS_RUN);
    capture_config_proposed(&want, CAPTURE_SENSOR_LIGHT, 1, 0x23);
    assert(same_config(&cfg, &want) && err_bytes == 0);
    assert(out.hub_socket != NULL &&
           strcmp(out.hub_socket, "/run/plant/hub.sock") == 0);
    assert(out.store_dir == NULL);
    assert(out.heartbeat_fd == -1);     /* no heartbeats unless asked */

    assert(parse_output(store, &cfg, &out, &err_bytes) == CAPTURE_ARGS_RUN);
    assert(out.store_dir != NULL && strcmp(out.store_dir, "store/soil") == 0);
    assert(out.hub_socket == NULL);

    for (i = 0; i < COUNT_OF(bad); i++) {
        capture_config before;
        capture_output out_before;

        memset(&cfg, 0x5a, sizeof cfg);
        memset(&out, 0x5a, sizeof out);
        before = cfg;
        out_before = out;
        assert(parse_output(bad[i], &cfg, &out, &err_bytes) ==
               CAPTURE_ARGS_ERROR);
        assert(err_bytes > 0);
        assert(memcmp(&cfg, &before, sizeof cfg) == 0);
        assert(memcmp(&out, &out_before, sizeof out) == 0);
    }
    assert(parse_output(help, &cfg, &out, &err_bytes) == CAPTURE_ARGS_HELP);
    assert(capture_parse_args_output(1, hub, &cfg, NULL, stderr) ==
           CAPTURE_ARGS_ERROR);

    /* The plain and store parsers are unchanged: --hub-socket is unknown. */
    assert(parse(hub, &cfg, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "unknown argument '--hub-socket'") != NULL);
    assert(parse_store(hub, &cfg, &dir, &err_bytes) == CAPTURE_ARGS_ERROR);
}

/*
 * test_heartbeat_fd: --heartbeat-fd N (3 or more, decimal), as the
 * supervisor appends it after the other arguments, with either output.
 * The plain and store parsers reject it as unknown.
 */
static void test_heartbeat_fd(void)
{
    static char *const hub_hb[] = {"--sensor", "light", "--bus", "1",
                                   "--hub-socket", "h.sock",
                                   "--heartbeat-fd", "3", NULL};
    static char *const store_hb[] = {"--sensor", "soil", "--bus", "1",
                                     "--store-dir", "d",
                                     "--heartbeat-fd", "1023", NULL};
    static char *const fd0[] = {"--sensor", "light", "--bus", "1",
                                "--hub-socket", "h", "--heartbeat-fd", "0",
                                NULL};
    static char *const fd2[] = {"--sensor", "light", "--bus", "1",
                                "--hub-socket", "h", "--heartbeat-fd", "2",
                                NULL};
    static char *const neg[] = {"--sensor", "light", "--bus", "1",
                                "--hub-socket", "h", "--heartbeat-fd", "-3",
                                NULL};
    static char *const word[] = {"--sensor", "light", "--bus", "1",
                                 "--hub-socket", "h", "--heartbeat-fd", "3x",
                                 NULL};
    static char *const huge[] = {"--sensor", "light", "--bus", "1",
                                 "--hub-socket", "h", "--heartbeat-fd",
                                 "2147483648", NULL};
    static char *const twice[] = {"--heartbeat-fd", "3", "--sensor", "light",
                                  "--bus", "1", "--hub-socket", "h",
                                  "--heartbeat-fd", "4", NULL};
    static char *const no_value[] = {"--sensor", "light", "--bus", "1",
                                     "--hub-socket", "h", "--heartbeat-fd",
                                     NULL};
    static char *const no_output[] = {"--sensor", "light", "--bus", "1",
                                      "--heartbeat-fd", "3", NULL};
    static char *const slow[] = {"--sensor", "light", "--bus", "1",
                                 "--hub-socket", "h", "--tick-ms", "20001",
                                 "--heartbeat-fd", "3", NULL};
    static char *const edge[] = {"--sensor", "light", "--bus", "1",
                                 "--hub-socket", "h", "--tick-ms", "20000",
                                 "--heartbeat-fd", "3", NULL};
    static char *const slow_no_hb[] = {"--sensor", "light", "--bus", "1",
                                       "--hub-socket", "h", "--tick-ms",
                                       "60000", NULL};
    static char *const *const bad[] = {fd0, fd2, neg, word, huge, twice,
                                       no_value, no_output, slow};
    static char *const plain[] = {"--sensor", "light", "--bus", "1",
                                  "--heartbeat-fd", "3", NULL};
    capture_config cfg;
    capture_output out;
    const char *dir = NULL;
    long err_bytes;
    size_t i;

    assert(parse_output(hub_hb, &cfg, &out, &err_bytes) == CAPTURE_ARGS_RUN);
    assert(err_bytes == 0 && out.heartbeat_fd == 3);
    assert(out.hub_socket != NULL && strcmp(out.hub_socket, "h.sock") == 0);
    assert(parse_output(store_hb, &cfg, &out, &err_bytes) ==
           CAPTURE_ARGS_RUN);
    assert(out.heartbeat_fd == 1023 && out.store_dir != NULL);

    for (i = 0; i < COUNT_OF(bad); i++) {
        capture_output before;

        memset(&out, 0x5a, sizeof out);
        before = out;
        assert(parse_output(bad[i], &cfg, &out, &err_bytes) ==
               CAPTURE_ARGS_ERROR);
        assert(err_bytes > 0);
        assert(memcmp(&out, &before, sizeof out) == 0);
    }
    /* One heartbeat per tick must beat the 30 s deadline: with
     * --heartbeat-fd the tick is at most 20 s; without it, unchanged. */
    assert(parse_output(edge, &cfg, &out, &err_bytes) == CAPTURE_ARGS_RUN);
    assert(cfg.tick_period_ns == INT64_C(20000000000) &&
           out.heartbeat_fd == 3);
    assert(parse_output(slow, &cfg, &out, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "with --heartbeat-fd, --tick-ms must be at "
                            "most 20000") != NULL);
    assert(parse_output(slow_no_hb, &cfg, &out, &err_bytes) ==
           CAPTURE_ARGS_RUN);
    assert(out.heartbeat_fd == -1);
    assert(parse_output(fd2, &cfg, &out, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "--heartbeat-fd must be a decimal descriptor "
                            "number from 3 to") != NULL);

    assert(parse(plain, &cfg, &err_bytes) == CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "unknown argument '--heartbeat-fd'") != NULL);
    assert(parse_store(store_hb, &cfg, &dir, &err_bytes) ==
           CAPTURE_ARGS_ERROR);
    assert(strstr(last_err, "unknown argument '--heartbeat-fd'") != NULL);
}

/* test_exit_status: 0 only for a clean stop, 2 for usage, 1 otherwise. */
static void test_exit_status(void)
{
    static const capture_exit failures[] = {
        CAPTURE_EXIT_OPEN_FAILED, CAPTURE_EXIT_CLOCK_FAILED,
        CAPTURE_EXIT_SLEEP_FAILED, CAPTURE_EXIT_SINK_FAILED,
        CAPTURE_EXIT_SEQUENCE_EXHAUSTED, CAPTURE_EXIT_CLOSE_FAILED,
        (capture_exit)99
    };
    size_t i;

    assert(capture_exit_status(CAPTURE_EXIT_STOPPED) == 0);
    assert(capture_exit_status(CAPTURE_EXIT_USAGE) == 2);
    for (i = 0; i < COUNT_OF(failures); i++) {
        assert(capture_exit_status(failures[i]) == 1);
    }
}

/* main: run every test; abort on the first failure. */
int main(void)
{
    test_defaults();
    test_overrides();
    test_address_forms();
    test_help();
    test_rejects();
    test_option_as_value();
    test_usage_text();
    test_store_dir();
    test_output();
    test_heartbeat_fd();
    test_exit_status();

    puts("capture argument tests passed (parsing only; no device, clock "
         "or bus used)");
    return 0;
}
