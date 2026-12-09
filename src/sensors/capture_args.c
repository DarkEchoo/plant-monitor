/*
 * src/sensors/capture_args.c: plant-capture option parsing, usage text and
 * exit-status mapping. Pure: no device, clock or file is touched. Options:
 * sensors/capture_args.h.
 */

#include "sensors/capture_args.h"

#include "sensors/bh1750.h"
#include "sensors/seesaw_soil.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define NSEC_PER_MSEC INT64_C(1000000)

/* The options, in the order they are looked up. */
typedef enum {
    OPT_SENSOR,
    OPT_BUS,
    OPT_ADDR,
    OPT_TICK_MS,
    OPT_EVERY,
    OPT_STORE_DIR,      /* capture_parse_args_store and _output only */
    OPT_HUB_SOCKET,     /* capture_parse_args_output only */
    OPT_HEARTBEAT_FD,   /* capture_parse_args_output only */
    OPT_COUNT
} option_id;

static const char *const option_names[OPT_COUNT] = {
    "--sensor", "--bus", "--addr", "--tick-ms", "--every", "--store-dir",
    "--hub-socket", "--heartbeat-fd"
};

/*
 * parse_decimal: digits only, no sign or space, at most max. strtoul alone
 * would accept " 1", "+1" and "-1" (as a huge value).
 */
static int parse_decimal(const char *text, unsigned long max,
                         unsigned long *out)
{
    char *end;
    unsigned long v;

    if (!isdigit((unsigned char)text[0])) {
        return 0;
    }
    errno = 0;
    v = strtoul(text, &end, 10);
    if (errno == ERANGE || *end != '\0' || v > max) {
        return 0;
    }
    *out = v;
    return 1;
}

/*
 * parse_address: "0x" plus hex digits, or decimal digits. A leading 0 is
 * decimal, never octal.
 */
static int parse_address(const char *text, unsigned long *out)
{
    char *end;
    unsigned long v;

    if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) {
        return parse_decimal(text, I2C_ADDRESS_7BIT_MAX, out);
    }
    if (!isxdigit((unsigned char)text[2])) {
        return 0;
    }
    errno = 0;
    v = strtoul(text + 2, &end, 16);
    if (errno == ERANGE || *end != '\0' || v > I2C_ADDRESS_7BIT_MAX) {
        return 0;
    }
    *out = v;
    return 1;
}

/* address_valid: an address the sensor's driver accepts. */
static int address_valid(capture_sensor sensor, unsigned long address)
{
    if (sensor == CAPTURE_SENSOR_LIGHT) {
        return address == BH1750_ADDRESS_ADDR_LOW ||
               address == BH1750_ADDRESS_ADDR_HIGH;
    }
    return address >= SOIL_ADDRESS_MIN && address <= SOIL_ADDRESS_MAX;
}

/* find_option: the option's id, or OPT_COUNT if unknown. */
static option_id find_option(const char *arg)
{
    int i;

    for (i = 0; i < OPT_COUNT; i++) {
        if (strcmp(arg, option_names[i]) == 0) {
            return (option_id)i;
        }
    }
    return OPT_COUNT;
}

/*
 * parse_args: every public parser. A NULL store_dir makes --store-dir an
 * unknown argument, and a NULL hub_socket makes --hub-socket one (and a
 * NULL heartbeat_fd --heartbeat-fd), exactly as before they existed.
 * With only store_dir, --store-dir is required; with both, exactly one
 * of the two is required. With --heartbeat-fd the tick may be at most
 * CAPTURE_ARGS_HB_TICK_MS_MAX (one heartbeat is sent per tick).
 */
static capture_args_result parse_args(int argc, char *const argv[],
                                      capture_config *cfg,
                                      const char **store_dir,
                                      const char **hub_socket,
                                      int *heartbeat_fd, FILE *err)
{
    const char *value[OPT_COUNT] = {NULL};
    const char *program;
    capture_config parsed;
    capture_sensor sensor;
    unsigned long bus;
    unsigned long v;
    int i;

    if (argc < 1 || argv == NULL || cfg == NULL || err == NULL) {
        return CAPTURE_ARGS_ERROR;
    }
    program = argv[0] != NULL ? argv[0] : "capture";

    for (i = 1; i < argc; i++) {
        const char *opt = argv[i];
        option_id id;

        if (opt == NULL) {
            fprintf(err, "%s: missing argument\n", program);
            return CAPTURE_ARGS_ERROR;
        }
        if (strcmp(opt, "--help") == 0) {
            return CAPTURE_ARGS_HELP;
        }
        id = find_option(opt);
        if (id == OPT_COUNT || (id == OPT_STORE_DIR && store_dir == NULL) ||
            (id == OPT_HUB_SOCKET && hub_socket == NULL) ||
            (id == OPT_HEARTBEAT_FD && heartbeat_fd == NULL)) {
            fprintf(err, "%s: unknown argument '%s'\n", program, opt);
            return CAPTURE_ARGS_ERROR;
        }
        if (value[id] != NULL) {
            fprintf(err, "%s: %s given more than once\n", program, opt);
            return CAPTURE_ARGS_ERROR;
        }
        if (i + 1 >= argc || argv[i + 1] == NULL ||
            strncmp(argv[i + 1], "--", 2) == 0) {
            fprintf(err, "%s: %s needs a value\n", program, opt);
            return CAPTURE_ARGS_ERROR;
        }
        value[id] = argv[++i];
    }

    if (value[OPT_SENSOR] == NULL) {
        fprintf(err, "%s: --sensor is required (light or soil)\n", program);
        return CAPTURE_ARGS_ERROR;
    }
    if (strcmp(value[OPT_SENSOR], "light") == 0) {
        sensor = CAPTURE_SENSOR_LIGHT;
    } else if (strcmp(value[OPT_SENSOR], "soil") == 0) {
        sensor = CAPTURE_SENSOR_SOIL;
    } else {
        fprintf(err, "%s: --sensor must be light or soil, not '%s'\n",
                program, value[OPT_SENSOR]);
        return CAPTURE_ARGS_ERROR;
    }
    if (value[OPT_BUS] == NULL) {
        fprintf(err, "%s: --bus is required; there is no default bus\n",
                program);
        return CAPTURE_ARGS_ERROR;
    }
    if (!parse_decimal(value[OPT_BUS], UINT_MAX, &bus)) {
        fprintf(err, "%s: --bus must be a decimal number from 0 to %u, "
                     "not '%s'\n", program, UINT_MAX, value[OPT_BUS]);
        return CAPTURE_ARGS_ERROR;
    }

    capture_config_proposed(&parsed, sensor, (unsigned)bus,
                            sensor == CAPTURE_SENSOR_LIGHT
                                ? BH1750_ADDRESS_ADDR_LOW
                                : SOIL_ADDRESS_MIN);

    if (value[OPT_ADDR] != NULL) {
        if (!parse_address(value[OPT_ADDR], &v) ||
            !address_valid(sensor, v)) {
            fprintf(err, "%s: --addr must be %s for %s, not '%s'\n",
                    program,
                    sensor == CAPTURE_SENSOR_LIGHT ? "0x23 or 0x5c"
                                                   : "0x36 to 0x39",
                    value[OPT_SENSOR], value[OPT_ADDR]);
            return CAPTURE_ARGS_ERROR;
        }
        parsed.address_7bit = (uint8_t)v;
    }
    if (value[OPT_TICK_MS] != NULL) {
        if (!parse_decimal(value[OPT_TICK_MS], CAPTURE_ARGS_TICK_MS_MAX,
                           &v) ||
            v < CAPTURE_ARGS_TICK_MS_MIN) {
            fprintf(err, "%s: --tick-ms must be %u to %u, not '%s'\n",
                    program, CAPTURE_ARGS_TICK_MS_MIN,
                    CAPTURE_ARGS_TICK_MS_MAX, value[OPT_TICK_MS]);
            return CAPTURE_ARGS_ERROR;
        }
        parsed.tick_period_ns = (int64_t)v * NSEC_PER_MSEC;
    }
    if (value[OPT_EVERY] != NULL) {
        if (!parse_decimal(value[OPT_EVERY], CAPTURE_ARGS_EVERY_MAX, &v) ||
            v < 1) {
            fprintf(err, "%s: --every must be 1 to %u, not '%s'\n",
                    program, CAPTURE_ARGS_EVERY_MAX, value[OPT_EVERY]);
            return CAPTURE_ARGS_ERROR;
        }
        parsed.sample_every_ticks = (uint32_t)v;
    }
    if (hub_socket != NULL && value[OPT_STORE_DIR] != NULL &&
        value[OPT_HUB_SOCKET] != NULL) {
        fprintf(err, "%s: give --hub-socket or --store-dir, not both\n",
                program);
        return CAPTURE_ARGS_ERROR;
    }
    if (hub_socket != NULL && value[OPT_STORE_DIR] == NULL &&
        value[OPT_HUB_SOCKET] == NULL) {
        fprintf(err, "%s: an output is required: --hub-socket PATH (the "
                     "hub) or --store-dir DIR (temporary per-sensor "
                     "storage)\n", program);
        return CAPTURE_ARGS_ERROR;
    }
    if (hub_socket != NULL && value[OPT_HUB_SOCKET] != NULL &&
        value[OPT_HUB_SOCKET][0] == '\0') {
        fprintf(err, "%s: --hub-socket must not be empty\n", program);
        return CAPTURE_ARGS_ERROR;
    }
    if (store_dir != NULL && hub_socket == NULL &&
        value[OPT_STORE_DIR] == NULL) {
        fprintf(err, "%s: --store-dir is required (an existing "
                     "directory)\n", program);
        return CAPTURE_ARGS_ERROR;
    }
    if (store_dir != NULL && value[OPT_STORE_DIR] != NULL &&
        value[OPT_STORE_DIR][0] == '\0') {
        fprintf(err, "%s: --store-dir must not be empty\n", program);
        return CAPTURE_ARGS_ERROR;
    }

    if (heartbeat_fd != NULL && value[OPT_HEARTBEAT_FD] != NULL &&
        (!parse_decimal(value[OPT_HEARTBEAT_FD], INT_MAX, &v) ||
         v <= 2ul)) {   /* 0-2 are stdin, stdout and stderr */
        fprintf(err, "%s: --heartbeat-fd must be a decimal descriptor "
                     "number from 3 to %d, not '%s'\n", program, INT_MAX,
                value[OPT_HEARTBEAT_FD]);
        return CAPTURE_ARGS_ERROR;
    }

    /* One heartbeat per tick, and the supervisor finds a child hung 30 s
     * after its last one: a longer tick would get a healthy capture
     * restarted. 20 s leaves a third of the deadline for overruns. */
    if (heartbeat_fd != NULL && value[OPT_HEARTBEAT_FD] != NULL &&
        parsed.tick_period_ns >
            (int64_t)CAPTURE_ARGS_HB_TICK_MS_MAX * NSEC_PER_MSEC) {
        fprintf(err, "%s: with --heartbeat-fd, --tick-ms must be at most "
                     "%u (one heartbeat per tick; the supervisor's "
                     "deadline is 30 s)\n", program,
                CAPTURE_ARGS_HB_TICK_MS_MAX);
        return CAPTURE_ARGS_ERROR;
    }

    *cfg = parsed;
    if (heartbeat_fd != NULL) {
        *heartbeat_fd = value[OPT_HEARTBEAT_FD] != NULL ? (int)v : -1;
    }
    if (store_dir != NULL) {
        *store_dir = value[OPT_STORE_DIR];
    }
    if (hub_socket != NULL) {
        *hub_socket = value[OPT_HUB_SOCKET];
    }
    return CAPTURE_ARGS_RUN;
}

/* capture_parse_args: see capture_args.h. */
capture_args_result capture_parse_args(int argc, char *const argv[],
                                       capture_config *cfg, FILE *err)
{
    return parse_args(argc, argv, cfg, NULL, NULL, NULL, err);
}

/* capture_parse_args_store: see capture_args.h. */
capture_args_result capture_parse_args_store(int argc, char *const argv[],
                                             capture_config *cfg,
                                             const char **store_dir,
                                             FILE *err)
{
    if (store_dir == NULL) {
        return CAPTURE_ARGS_ERROR;
    }
    return parse_args(argc, argv, cfg, store_dir, NULL, NULL, err);
}

/* capture_parse_args_output: see capture_args.h. */
capture_args_result capture_parse_args_output(int argc, char *const argv[],
                                              capture_config *cfg,
                                              capture_output *out, FILE *err)
{
    capture_output parsed = {NULL, NULL, -1};
    capture_args_result r;

    if (out == NULL) {
        return CAPTURE_ARGS_ERROR;
    }
    r = parse_args(argc, argv, cfg, &parsed.store_dir, &parsed.hub_socket,
                   &parsed.heartbeat_fd, err);
    if (r == CAPTURE_ARGS_RUN) {
        *out = parsed;
    }
    return r;
}

/* capture_usage: the --help text. */
void capture_usage(FILE *out, const char *program)
{
    fprintf(out,
        "usage: %s --sensor light|soil --bus N\n"
        "       (--hub-socket PATH | --store-dir DIR)\n"
        "       [--addr ADDR] [--tick-ms N] [--every N]\n"
        "       [--heartbeat-fd N]\n"
        "\n"
        "Capture one sensor on /dev/i2c-N. Run one process per sensor.\n"
        "\n"
        "  --sensor light|soil  which sensor this process captures\n"
        "  --bus N              I2C bus number. --bus is required; there is\n"
        "                       no default, because initialization writes\n"
        "                       to the bus.\n"
        "  --addr ADDR          light 0x23 (default) or 0x5c; soil 0x36\n"
        "                       (default) to 0x39\n"
        "  --tick-ms N          heartbeat tick, %u to %u ms\n"
        "                       (PROPOSED default 10000)\n"
        "  --every N            ticks between attempts, 1 to %u\n"
        "                       (PROPOSED default: light 1, soil 6)\n"
        "  --hub-socket PATH    send each reading to the hub on this\n"
        "                       Unix-domain socket (wire v1). Readings that\n"
        "                       cannot be sent are logged and dropped;\n"
        "                       capture keeps running.\n"
        "  --store-dir DIR      existing directory for this sensor's\n"
        "                       storage log. TEMPORARY per-sensor integration until\n"
        "                       the hub exists: use one directory per sensor;\n"
        "                       sequence numbers are per process, not\n"
        "                       hub-wide. A previous run's log in DIR is\n"
        "                       refused (no recovery yet).\n"
        "  --heartbeat-fd N     also send a 16-byte heartbeat (contract v1,\n"
        "                       include/ipc/heartbeat.h) on descriptor N\n"
        "                       every tick. plant-supervisor adds\n"
        "                       --heartbeat-fd 3 for a NAME:hb=light|soil\n"
        "                       child; without it none is sent. With it,\n"
        "                       --tick-ms is at most 20000. Give it only\n"
        "                       a pipe: N is set non-blocking. N not open\n"
        "                       for writing exits 2; a heartbeat write\n"
        "                       failing while running exits 1.\n"
        "  --help               show this text\n"
        "\n"
        "Numbers are decimal; hex only for --addr (0x23). A leading 0 is\n"
        "decimal. The rates, backoff and reinitialization policy are\n"
        "PROPOSED values awaiting agreement, not requirements.\n"
        "\n"
        "Exit status: 0 after a requested stop, 1 for any failure, 2 for a\n"
        "usage error.\n",
        program, CAPTURE_ARGS_TICK_MS_MIN, CAPTURE_ARGS_TICK_MS_MAX,
        CAPTURE_ARGS_EVERY_MAX);
}

/* capture_exit_status: see capture_args.h. */
int capture_exit_status(capture_exit result)
{
    if (result == CAPTURE_EXIT_STOPPED) {
        return 0;
    }
    return result == CAPTURE_EXIT_USAGE ? 2 : 1;
}
