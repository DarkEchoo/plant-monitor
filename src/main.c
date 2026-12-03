#include "analysis/plant_analysis.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/*
 * plant-monitor --simulate: a SIMULATED demonstration of the plant
 * analysis. It feeds a scripted sequence of made-up readings (labelled
 * SIMULATED on every line) and prints the advice at a few points. It
 * never opens a sensor; live readings go through plant-hub.
 */

#define SEC PLANT_NS_PER_S

/* add: one SIMULATED reading. */
static void add(plant_analysis *pa, uint8_t type, uint64_t t, uint32_t v)
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.record_type = type;
    r.flags = STORAGE_FLAG_VALID | STORAGE_FLAG_SIMULATED;
    r.monotonic_ns = t;
    r.sensor_value = v;
    r.source_sequence = 1;
    (void)plant_analysis_add(pa, &r);
}

/* show: one SIMULATED advice line at t. */
static int show(plant_analysis *pa, uint64_t t, const char *step)
{
    plant_analysis_result res;

    if (plant_analysis_evaluate(pa, t, &res) != PLANT_ANALYSIS_OK) {
        fprintf(stderr, "SIMULATED evaluate failed\n");
        return 1;
    }
    char median[16];

    if (res.soil_have_median) {
        (void)snprintf(median, sizeof median, "%" PRIu32,
                       res.soil_median_counts);
    } else {
        (void)snprintf(median, sizeof median, "none");
    }
    if (printf("SIMULATED step=%s advice=%s light=%s soil=%s "
               "soil_median_counts=%s light_mlx_hours_this_hour=%" PRIu64
               "\n", step, plant_advice_name(res.advice),
               plant_light_verdict_name(res.light),
               plant_soil_state_name(res.soil), median,
               res.light_mlx_hours_this_hour) < 0) {
        return 1;
    }
    return 0;
}

/* main: run the SIMULATED demonstration; 0 ok, 1 failure, 2 usage. */
int main(int argc, char **argv)
{
    static plant_analysis pa;
    uint64_t t;
    int failed = 0;

    if (argc != 2 || strcmp(argv[1], "--simulate") != 0) {
        fprintf(stderr, "usage: %s --simulate\n", argv[0]);
        fprintf(stderr, "live readings are analysed by plant-hub\n");
        return 2;
    }
    if (plant_analysis_init(&pa, NULL) != PLANT_ANALYSIS_OK) {
        fprintf(stderr, "SIMULATED analysis init failed\n");
        return 1;
    }
    /* Five minutes of made-up readings near the measured references. */
    for (t = 10 * SEC; t <= 300 * SEC; t += 10 * SEC) {
        add(&pa, STORAGE_RECORD_TYPE_LIGHT, t, 336000);
        if (t % (60 * SEC) == 0) {
            add(&pa, STORAGE_RECORD_TYPE_SOIL, t, 850);
        }
    }
    failed |= show(&pa, 300 * SEC, "moist_soil");
    for (t = 360 * SEC; t <= 480 * SEC; t += 60 * SEC) {
        add(&pa, STORAGE_RECORD_TYPE_LIGHT, t, 336000);
        add(&pa, STORAGE_RECORD_TYPE_SOIL, t, 322);
    }
    failed |= show(&pa, 480 * SEC, "probe_in_air");
    if (fflush(stdout) != 0) {
        failed = 1;
    }
    return failed ? 1 : 0;
}
