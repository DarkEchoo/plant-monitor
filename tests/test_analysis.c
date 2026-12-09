#include "analysis/plant_analysis.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "tests rely on assert; do not build them with NDEBUG"
#endif

/*
 * Tests for the plant analysis (analysis/plant_analysis.h). Every record
 * is SIMULATED test data built here, and every time is a hand-picked fake
 * monotonic time: no sensor or clock is used, and no value is a
 * measurement. The defaults' references (air 322, moist 850) come from
 * docs/reviews/M4-sensor-calibration-results.md and are only checked,
 * not re-measured, here.
 */

#define S PLANT_NS_PER_S
#define H (UINT64_C(3600) * S)
#define T0 (UINT64_C(1000) * S)   /* an arbitrary boot-relative start */

static plant_analysis pa;
static plant_analysis_result res;

/* rec: a SIMULATED record of type at mono_ns with value and validity. */
static storage_record rec(uint8_t type, uint64_t mono_ns, uint32_t value,
                          int valid)
{
    storage_record r;

    memset(&r, 0, sizeof r);
    r.record_type = type;
    r.flags = STORAGE_FLAG_SIMULATED | (valid ? STORAGE_FLAG_VALID : 0);
    r.monotonic_ns = mono_ns;
    r.wall_clock_ns = UINT64_C(1700000000) * S + mono_ns;
    r.sensor_value = value;
    r.source_sequence = 1;
    return r;
}

/* soil: add one soil reading; the status. */
static plant_analysis_status soil(uint64_t t, uint32_t counts, int valid)
{
    storage_record r = rec(STORAGE_RECORD_TYPE_SOIL, t, counts, valid);

    return plant_analysis_add(&pa, &r);
}

/* light: add one light reading; the status. */
static plant_analysis_status light(uint64_t t, uint32_t mlx, int valid)
{
    storage_record r = rec(STORAGE_RECORD_TYPE_LIGHT, t, mlx, valid);

    return plant_analysis_add(&pa, &r);
}

/* eval: evaluate at t into res. */
static void eval(uint64_t t)
{
    assert(plant_analysis_evaluate(&pa, t, &res) == PLANT_ANALYSIS_OK);
}

/* fresh: an empty analysis with cfg (NULL: defaults). */
static void fresh(const plant_analysis_config *cfg)
{
    assert(plant_analysis_init(&pa, cfg) == PLANT_ANALYSIS_OK);
}

/* soil3: three soil readings of counts at t - 2 s, t - 1 s and t. */
static void soil3(uint64_t t, uint32_t counts)
{
    assert(soil(t - 2 * S, counts, 1) == PLANT_ANALYSIS_OK);
    assert(soil(t - S, counts, 1) == PLANT_ANALYSIS_OK);
    assert(soil(t, counts, 1) == PLANT_ANALYSIS_OK);
}

/* light_run: valid light readings of mlx every 10 s in [from, to]. */
static void light_run(uint64_t from, uint64_t to, uint32_t mlx)
{
    uint64_t t;

    for (t = from; t <= to; t += 10 * S) {
        assert(light(t, mlx, 1) == PLANT_ANALYSIS_OK);
    }
}

/*
 * test_defaults: the defaults are the measured references, the trend and
 * band bounds from the measured noise, the team's dry threshold (500,
 * chosen 2026-12-09, not a measured dry point) and no light target.
 */
static void test_defaults(void)
{
    plant_analysis_config c;

    plant_analysis_default_config(&c);
    assert(c.soil_air_ref_counts == 322);
    assert(c.soil_moist_ref_counts == 850);
    assert(c.soil_near_air_margin_counts == 30);
    assert(c.soil_moist_band_counts == 55);
    assert(c.soil_trend_min_change_counts == 75);
    assert(c.soil_dry_threshold_set == 1);
    assert(c.soil_dry_threshold_counts == 500);
    assert(c.soil_dry_threshold_measured == 0);   /* a team choice */
    assert(PLANT_SOIL_DRY_THRESHOLD_COUNTS == 500);
    assert(c.light_target_set == 0);
    assert(c.light_interval_ns == 10 * S);
    assert(c.soil_interval_ns == 60 * S);
    /* The moisture estimate's ends are provisional, not measured. */
    assert(c.soil_estimate_dry_ref_counts == 300);
    assert(c.soil_estimate_wet_ref_counts == 1000);
    assert(c.soil_estimate_refs_measured == 0);
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);
    assert(plant_analysis_init(&pa, NULL) == PLANT_ANALYSIS_OK);
    assert(memcmp(&pa.cfg, &c, sizeof c) == 0);
}

/* test_bad_config: contradictory settings are refused. */
static void test_bad_config(void)
{
    plant_analysis_config c;

    /* The NEAR_AIR bound reaches the moist band: 322 + 30 >= 850 - 498.
     * (No dry threshold here: 500 would not fit below a 353 band.) */
    plant_analysis_default_config(&c);
    c.soil_dry_threshold_set = 0;
    c.soil_moist_band_counts = 498;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_moist_band_counts = 497;   /* 352 < 353 */
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);

    /* The default dry threshold (500) must stay below the moist band. */
    plant_analysis_default_config(&c);
    c.soil_moist_band_counts = 350;   /* 850 - 350 = 500: not above it */
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_moist_band_counts = 349;   /* 501 */
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);

    /* A band wider than the reference itself. */
    plant_analysis_default_config(&c);
    c.soil_moist_band_counts = 851;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);

    /* A dry threshold must lie strictly between the two bounds. */
    plant_analysis_default_config(&c);
    c.soil_dry_threshold_set = 1;
    c.soil_dry_threshold_counts = 352;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_dry_threshold_counts = 795;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_dry_threshold_counts = 353;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);
    c.soil_dry_threshold_counts = 794;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);

    /* A measured dry threshold must also be set. */
    plant_analysis_default_config(&c);
    c.soil_dry_threshold_set = 0;
    c.soil_dry_threshold_measured = 1;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_dry_threshold_set = 1;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);

    /* A light target must be 1 to 2,000,000 lux-hours. */
    plant_analysis_default_config(&c);
    c.light_target_set = 1;
    c.light_target_lux_hours_per_day = 0;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.light_target_lux_hours_per_day = 2000001;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.light_target_lux_hours_per_day = 2000000;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);

    /* Intervals and the trend bound must be nonzero. */
    plant_analysis_default_config(&c);
    c.light_interval_ns = 0;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    plant_analysis_default_config(&c);
    c.soil_interval_ns = 0;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    plant_analysis_default_config(&c);
    c.soil_trend_min_change_counts = 0;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);

    /* The estimate's wet end must be above its dry end. */
    plant_analysis_default_config(&c);
    c.soil_estimate_wet_ref_counts = 300;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_estimate_wet_ref_counts = 299;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_BAD_CONFIG);
    c.soil_estimate_wet_ref_counts = 301;
    assert(plant_analysis_init(&pa, &c) == PLANT_ANALYSIS_OK);
}

/* test_arguments: NULL pointers change nothing. */
static void test_arguments(void)
{
    storage_record r = rec(STORAGE_RECORD_TYPE_SOIL, T0, 850, 1);

    fresh(NULL);
    assert(plant_analysis_init(NULL, NULL) == PLANT_ANALYSIS_ARGUMENT);
    assert(plant_analysis_add(NULL, &r) == PLANT_ANALYSIS_ARGUMENT);
    assert(plant_analysis_add(&pa, NULL) == PLANT_ANALYSIS_ARGUMENT);
    assert(plant_analysis_evaluate(NULL, T0, &res) == PLANT_ANALYSIS_ARGUMENT);
    assert(plant_analysis_evaluate(&pa, T0, NULL) == PLANT_ANALYSIS_ARGUMENT);
    assert(!pa.soil.seen);
}

/* test_empty: no readings at all is NO_DATA, never a verdict. */
static void test_empty(void)
{
    fresh(NULL);
    eval(T0);
    assert(res.light_status == PLANT_SENSOR_NEVER_SEEN);
    assert(res.soil_status == PLANT_SENSOR_NEVER_SEEN);
    assert(res.light == PLANT_LIGHT_UNAVAILABLE);
    assert(res.soil == PLANT_SOIL_UNAVAILABLE);
    assert(res.trend == PLANT_TREND_UNKNOWN);
    assert(res.advice == PLANT_ADVICE_NO_DATA);
    assert(!res.soil_have_median && !res.trend_have);
    assert(res.light_mlx_hours_24h == 0 && res.light_coverage_pct_24h == 0);
    assert(!res.light_target_set && res.soil_dry_threshold_set);
    assert(!res.soil_dry_threshold_measured);
}

/* test_ignored: records the analysis cannot place are counted, unused. */
static void test_ignored(void)
{
    storage_record r;

    fresh(NULL);
    r = rec(STORAGE_RECORD_TYPE_SOIL, 0, 850, 1);
    r.flags |= STORAGE_FLAG_TIME_UNAVAILABLE;
    assert(plant_analysis_add(&pa, &r) == PLANT_ANALYSIS_IGNORED);
    assert(pa.soil.untimed == 1 && !pa.soil.seen);

    r = rec(STORAGE_RECORD_TYPE_START, T0, 0, 0);
    assert(plant_analysis_add(&pa, &r) == PLANT_ANALYSIS_IGNORED);

    assert(soil(T0, 850, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - 1, 100, 1) == PLANT_ANALYSIS_IGNORED);   /* older */
    assert(pa.soil.out_of_order == 1 && pa.soil.valid == 1);
    assert(soil(T0, 850, 1) == PLANT_ANALYSIS_OK);            /* same time */

    assert(light(T0, 1000, 1) == PLANT_ANALYSIS_OK);
    assert(light(T0 - 1, 1000, 1) == PLANT_ANALYSIS_IGNORED);
    assert(pa.light.out_of_order == 1);

    /* Valid values beyond the drivers are refused; the largest are used.
     * An invalid soil reading may carry a large rejected value. */
    assert(soil(T0 + S, PLANT_SOIL_MAX_VALID_COUNTS + 1, 1)
           == PLANT_ANALYSIS_IGNORED);
    assert(pa.soil.out_of_range == 1);
    assert(soil(T0 + S, PLANT_SOIL_MAX_VALID_COUNTS, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 + 2 * S, 65535, 0) == PLANT_ANALYSIS_OK);
    assert(light(T0 + S, PLANT_LIGHT_SATURATED_MLX + 1, 1)
           == PLANT_ANALYSIS_IGNORED);
    assert(pa.light.out_of_range == 1);
    assert(light(T0 + S, PLANT_LIGHT_SATURATED_MLX, 1) == PLANT_ANALYSIS_OK);

    /* TIME_UNAVAILABLE with a monotonic time (only the wall-clock read
     * failed) is still used: only the monotonic time matters here. */
    fresh(NULL);
    r = rec(STORAGE_RECORD_TYPE_SOIL, T0, 850, 1);
    r.flags |= STORAGE_FLAG_TIME_UNAVAILABLE;
    r.wall_clock_ns = 0;
    assert(plant_analysis_add(&pa, &r) == PLANT_ANALYSIS_OK);
    assert(pa.soil.valid == 1 && pa.soil.untimed == 0);

    /* Three readings with the same time count as three. */
    assert(soil(T0, 840, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 860, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil_readings_used == 3 && res.soil_median_counts == 850);
}

/* test_soil_median: 3, 4 and 5 readings; the ring; age; invalid ones. */
static void test_soil_median(void)
{
    fresh(NULL);
    assert(soil(T0, 830, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 + 60 * S, 870, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 60 * S);
    assert(!res.soil_have_median && res.soil_readings_used == 2);
    assert(res.soil == PLANT_SOIL_COLLECTING);

    assert(soil(T0 + 120 * S, 850, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 120 * S);
    assert(res.soil_have_median && res.soil_median_counts == 850);
    assert(res.soil_readings_used == 3);

    assert(soil(T0 + 180 * S, 861, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 180 * S);   /* 830 850 861 870: (850 + 861) / 2 = 855 */
    assert(res.soil_median_counts == 855 && res.soil_readings_used == 4);

    assert(soil(T0 + 240 * S, 900, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 240 * S);   /* 830 850 861 870 900 */
    assert(res.soil_median_counts == 861 && res.soil_readings_used == 5);

    /* A sixth replaces the oldest (830): 850 861 870 900 910. */
    assert(soil(T0 + 300 * S, 910, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 300 * S);
    assert(res.soil_median_counts == 870 && res.soil_readings_used == 5);

    /* An invalid reading never enters the window. */
    assert(soil(T0 + 360 * S, 0, 0) == PLANT_ANALYSIS_OK);
    eval(T0 + 360 * S);
    assert(res.soil_median_counts == 870 && res.soil_readings_used == 5);

    /* Age: at exactly 600 s a reading counts; 1 ns later it does not. A
     * 300 s soil interval keeps the sensor OK (stale after 900 s), so
     * only the age rule is tested. */
    {
        plant_analysis_config c;

        plant_analysis_default_config(&c);
        c.soil_interval_ns = 300 * S;
        fresh(&c);
    }
    assert(soil(T0, 800, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 + 60 * S, 850, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 + 120 * S, 860, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 600 * S);
    assert(res.soil_readings_used == 3 && res.soil_median_counts == 850);
    eval(T0 + 600 * S + 1);
    assert(res.soil_readings_used == 2 && !res.soil_have_median);
}

/* test_soil_noise: one or two outliers cannot move the median out of
 * the moist band; three can. */
static void test_soil_noise(void)
{
    static const uint32_t one[5] = { 850, 700, 860, 840, 855 };
    static const uint32_t two[5] = { 850, 700, 860, 710, 840 };
    static const uint32_t three[5] = { 850, 700, 720, 710, 840 };
    const uint32_t *sets[3] = { one, two, three };
    static const uint32_t want[3] = { 850, 840, 720 };
    static const plant_soil_state state[3] = {
        PLANT_SOIL_AT_MOIST_REF, PLANT_SOIL_AT_MOIST_REF,
        PLANT_SOIL_BELOW_MOIST_REF };
    unsigned s;
    unsigned i;

    for (s = 0; s < 3; s++) {
        fresh(NULL);
        for (i = 0; i < 5; i++) {
            assert(soil(T0 + i * 60 * S, sets[s][i], 1) == PLANT_ANALYSIS_OK);
        }
        eval(T0 + 4 * 60 * S);
        assert(res.soil_median_counts == want[s]);
        assert(res.soil == state[s]);
    }
}

/* test_soil_states: the exact bounds 352/353, 500/501 (the default dry
 * threshold) and 794/795, and a dry threshold only when one is set. */
static void test_soil_states(void)
{
    plant_analysis_config c;
    plant_analysis_config unset;
    static const uint32_t counts[] = { 0, 352, 353, 600, 601, 794, 795, 4095 };
    static const uint32_t def_counts[] = {
        0, 352, 353, 499, 500, 501, 794, 795, 4095 };
    static const plant_soil_state dry500[] = {
        PLANT_SOIL_NEAR_AIR, PLANT_SOIL_NEAR_AIR, PLANT_SOIL_DRY,
        PLANT_SOIL_DRY, PLANT_SOIL_DRY, PLANT_SOIL_BELOW_MOIST_REF,
        PLANT_SOIL_BELOW_MOIST_REF, PLANT_SOIL_AT_MOIST_REF,
        PLANT_SOIL_AT_MOIST_REF };
    static const plant_soil_state no_dry[] = {
        PLANT_SOIL_NEAR_AIR, PLANT_SOIL_NEAR_AIR, PLANT_SOIL_BELOW_MOIST_REF,
        PLANT_SOIL_BELOW_MOIST_REF, PLANT_SOIL_BELOW_MOIST_REF,
        PLANT_SOIL_BELOW_MOIST_REF, PLANT_SOIL_AT_MOIST_REF,
        PLANT_SOIL_AT_MOIST_REF };
    static const plant_soil_state dry600[] = {
        PLANT_SOIL_NEAR_AIR, PLANT_SOIL_NEAR_AIR, PLANT_SOIL_DRY,
        PLANT_SOIL_DRY, PLANT_SOIL_BELOW_MOIST_REF,
        PLANT_SOIL_BELOW_MOIST_REF, PLANT_SOIL_AT_MOIST_REF,
        PLANT_SOIL_AT_MOIST_REF };
    unsigned i;

    /* The defaults: DRY at or below 500, NEAR_AIR still first. */
    for (i = 0; i < sizeof def_counts / sizeof def_counts[0]; i++) {
        fresh(NULL);
        soil3(T0, def_counts[i]);
        eval(T0);
        assert(res.soil == dry500[i]);
        assert(res.soil_dry_threshold_set);
    }

    /* With the threshold unset, there is never a DRY state. */
    plant_analysis_default_config(&unset);
    unset.soil_dry_threshold_set = 0;
    for (i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        fresh(&unset);
        soil3(T0, counts[i]);
        eval(T0);
        assert(res.soil == no_dry[i]);
        assert(res.soil != PLANT_SOIL_DRY);
        assert(!res.soil_dry_threshold_set);
    }

    /* A dry value that is present but not set is never used. */
    plant_analysis_default_config(&c);
    c.soil_dry_threshold_set = 0;
    c.soil_dry_threshold_counts = 600;
    fresh(&c);
    soil3(T0, 500);
    eval(T0);
    assert(res.soil == PLANT_SOIL_BELOW_MOIST_REF);

    c.soil_dry_threshold_set = 1;
    c.soil_dry_threshold_counts = 600;   /* SIMULATED setting, not a
                                            measured dry point */
    for (i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        fresh(&c);
        soil3(T0, counts[i]);
        eval(T0);
        assert(res.soil == dry600[i]);
        assert(res.soil_dry_threshold_set);
    }
}

/* test_sensor_status: stale after 3 intervals, failing after 3 invalid,
 * recovering with a valid reading; STALE with only invalid ones. */
static void test_sensor_status(void)
{
    fresh(NULL);
    soil3(T0, 850);
    eval(T0 + 180 * S);   /* exactly 3 soil intervals */
    assert(res.soil_status == PLANT_SENSOR_OK);
    eval(T0 + 180 * S + 1);
    assert(res.soil_status == PLANT_SENSOR_STALE);
    assert(res.soil == PLANT_SOIL_UNAVAILABLE);
    assert(!res.soil_have_median);

    assert(soil(T0 + 190 * S, 0, 0) == PLANT_ANALYSIS_OK);
    assert(soil(T0 + 191 * S, 0, 0) == PLANT_ANALYSIS_OK);
    eval(T0 + 191 * S);
    assert(res.soil_status == PLANT_SENSOR_STALE);
    assert(soil(T0 + 192 * S, 0, 0) == PLANT_ANALYSIS_OK);
    eval(T0 + 192 * S);
    assert(res.soil_status == PLANT_SENSOR_FAILING);
    assert(res.soil == PLANT_SOIL_UNAVAILABLE);

    /* A valid reading ends the streak. The three 850s from T0 are about
     * 200 s old, still within 10 min, so with this one the median of
     * four is back. */
    assert(soil(T0 + 200 * S, 850, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 200 * S);
    assert(res.soil_status == PLANT_SENSOR_OK);
    assert(res.soil == PLANT_SOIL_AT_MOIST_REF);

    /* Invalid readings only, fewer than 3: seen but STALE. */
    fresh(NULL);
    assert(light(T0, 0, 0) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.light_status == PLANT_SENSOR_STALE);
    assert(res.light == PLANT_LIGHT_UNAVAILABLE);

    /* Light: 3 x 10 s. */
    fresh(NULL);
    assert(light(T0, 1000, 1) == PLANT_ANALYSIS_OK);
    eval(T0 + 30 * S);
    assert(res.light_status == PLANT_SENSOR_OK);
    eval(T0 + 30 * S + 1);
    assert(res.light_status == PLANT_SENSOR_STALE);
}

/* soil5: five soil readings of counts at t - 4 s ... t (a full median). */
static void soil5(uint64_t t, uint32_t counts)
{
    uint64_t k;

    for (k = 4; k > 0; k--) {
        assert(soil(t - k * S, counts, 1) == PLANT_ANALYSIS_OK);
    }
    assert(soil(t, counts, 1) == PLANT_ANALYSIS_OK);
}

/*
 * test_trend: the 5-reading median about 1 h ago against now, with the
 * exact noise bound, the 80-minute limit, one history point per 10 min,
 * the newest point in range, the ring wrapping, and no trend from fewer
 * than 5 readings.
 */
static void test_trend(void)
{
    static const uint32_t now_counts[] = { 775, 776, 924, 925 };
    static const plant_soil_trend want[] = {
        PLANT_TREND_DRYING, PLANT_TREND_STABLE, PLANT_TREND_STABLE,
        PLANT_TREND_RISING };
    static const int64_t per_hour[] = { -75, -74, 74, 75 };
    unsigned i;
    uint64_t k;

    for (i = 0; i < 4; i++) {
        fresh(NULL);
        soil5(T0, 850);
        eval(T0);                       /* history: 850 at T0 */
        assert(res.trend == PLANT_TREND_UNKNOWN && !res.trend_have);
        soil5(T0 + H, now_counts[i]);   /* replaces all five 850s */
        eval(T0 + H);
        assert(res.soil_median_counts == now_counts[i]);
        assert(res.trend_have);
        assert(res.trend == want[i]);
        assert(res.soil_trend_counts_per_hour == per_hour[i]);
    }

    /* Under 1 h old: no trend yet. */
    fresh(NULL);
    soil5(T0, 850);
    eval(T0);
    soil5(T0 + H - S, 700);
    eval(T0 + H - S);
    assert(!res.trend_have && res.trend == PLANT_TREND_UNKNOWN);

    /* Over 80 minutes old: no trend. */
    fresh(NULL);
    soil5(T0, 850);
    eval(T0);
    soil5(T0 + 4800 * S + 1, 700);
    eval(T0 + 4800 * S + 1);
    assert(!res.trend_have);

    /* At most one history point per 10 minutes: an evaluation 5 minutes
     * later saves nothing, so 1 h after it only the T0 point is in range. */
    fresh(NULL);
    soil5(T0, 850);
    eval(T0);
    soil5(T0 + 300 * S, 700);
    eval(T0 + 300 * S);
    assert(pa.history_used == 1);
    soil5(T0 + 300 * S + H, 700);
    eval(T0 + 300 * S + H);   /* the T0 point is 65 min old: used */
    assert(res.trend_have && res.trend == PLANT_TREND_DRYING);
    assert(res.soil_trend_counts_per_hour == -138);   /* -150 x 60 / 65 */

    /* Two points in range (70 and 60 min old): the newer one is used. */
    fresh(NULL);
    soil5(T0, 850);
    eval(T0);                               /* point: 850 at T0 */
    soil5(T0 + 600 * S, 800);
    eval(T0 + 600 * S);                     /* point: 800 at T0 + 10 min */
    soil5(T0 + 600 * S + H, 800);
    eval(T0 + 600 * S + H);
    assert(res.trend_have);
    assert(res.soil_trend_counts_per_hour == 0);   /* 800 - 800, not -50 */
    assert(res.trend == PLANT_TREND_STABLE);

    /* Per-hour rate scales by the real age: -80 over 80 min is -60/h. */
    fresh(NULL);
    soil5(T0, 850);
    eval(T0);
    soil5(T0 + 4800 * S, 770);
    eval(T0 + 4800 * S);
    assert(res.trend == PLANT_TREND_DRYING);
    assert(res.soil_trend_counts_per_hour == -60);

    /* A 3-reading median is reported but gives no trend and saves no
     * point: the 75-count bound holds only for 5-reading medians. */
    fresh(NULL);
    soil3(T0, 850);
    eval(T0);
    assert(res.soil_have_median && !res.trend_have);
    assert(pa.history_used == 0);
    soil5(T0 + H, 700);
    eval(T0 + H);
    assert(!res.trend_have);

    /* The 144-point ring wraps: 145 points 10 min apart, then a trend
     * against the point 1 h back still works. */
    fresh(NULL);
    for (k = 0; k <= PLANT_SOIL_HISTORY_SLOTS; k++) {
        soil5(T0 + k * 600 * S, (uint32_t)(800 + (k % 2)));
        eval(T0 + k * 600 * S);
    }
    assert(pa.history_used == PLANT_SOIL_HISTORY_SLOTS);
    assert(pa.history_next == 1);
    assert(res.trend_have && res.trend == PLANT_TREND_STABLE);
    assert(res.soil_trend_counts_per_hour == 0);   /* k=144 vs k=138 */
}

/* LT: a light test base on an hour boundary (monotonic hour 10). */
#define LT (UINT64_C(10) * H)

/*
 * cover: light readings of mlx that cover exactly secs from base: one
 * at base - 10 s (the first covers nothing), then every 10 s from base
 * to base + secs - 10 s. The time of the last one.
 */
static uint64_t cover(uint64_t base, uint64_t secs, uint32_t mlx)
{
    assert(light(base - 10 * S, mlx, 1) == PLANT_ANALYSIS_OK);
    light_run(base, base + (secs - 10) * S, mlx);
    return base + (secs - 10) * S;
}

/*
 * eval_next_hour: one more reading of mlx at the start of the hour after
 * last (it keeps the sensor OK and lands in the current hour, which no
 * 24 h total includes), then evaluate there. The time.
 */
static uint64_t eval_next_hour(uint64_t last, uint32_t mlx)
{
    uint64_t t = (last / H + 1) * H;

    assert(light(t, mlx, 1) == PLANT_ANALYSIS_OK);
    eval(t);
    return t;
}

/* test_light_credit: first reading 0 s, then the time since the last
 * reading, capped at 20 s; invalid readings cover nothing. */
static void test_light_credit(void)
{
    uint64_t t;

    /* 100 lx covering exactly 1 h of hour 10, evaluated in hour 11. */
    fresh(NULL);
    eval_next_hour(cover(LT, 3600, 100000), 100000);
    assert(res.light_mlx_hours_24h == 100000);   /* 100 lux-hours */
    assert(res.light_coverage_pct_24h == 4);     /* 3600/86400 = 4.17% */
    assert(res.light_status == PLANT_SENSOR_OK);
    assert(res.light == PLANT_LIGHT_INSUFFICIENT_DATA);
    /* The reading at 11 h covers 10 s of the current hour:
     * 100,000 x 10,000 / 3,600,000 = 277 mlx-h, reported apart. */
    assert(res.light_mlx_hours_this_hour == 277);

    /* Gaps: readings at 0, 10 and 60 s cover 10 s + 20 s (the 50 s gap
     * is capped) = 30 s. At 3600 lx (3,600,000 mlx) that is
     * 3,600,000 mlx x 30,000 ms / 3,600,000 ms-per-h = 30,000 mlx-h. */
    fresh(NULL);
    assert(light(LT, 3600000, 1) == PLANT_ANALYSIS_OK);
    assert(light(LT + 10 * S, 3600000, 1) == PLANT_ANALYSIS_OK);
    assert(light(LT + 60 * S, 3600000, 1) == PLANT_ANALYSIS_OK);
    eval(LT + H);
    assert(res.light_mlx_hours_24h == 30000);

    /* An invalid reading in the middle: 0, 10 (invalid), 20 s. The
     * reading at 20 s covers 10 s; the invalid one covers nothing. */
    fresh(NULL);
    assert(light(LT, 3600000, 1) == PLANT_ANALYSIS_OK);
    assert(light(LT + 10 * S, 0, 0) == PLANT_ANALYSIS_OK);
    assert(light(LT + 20 * S, 3600000, 1) == PLANT_ANALYSIS_OK);
    eval(LT + H);
    assert(res.light_mlx_hours_24h == 10000);

    /* An hour of invalid readings after one valid one covers no time:
     * coverage stays 0%, not 4%. */
    fresh(NULL);
    assert(light(LT, 3600000, 1) == PLANT_ANALYSIS_OK);
    for (t = LT + 10 * S; t <= LT + H; t += 10 * S) {
        assert(light(t, 0, 0) == PLANT_ANALYSIS_OK);
    }
    eval(LT + H);
    assert(res.light_status == PLANT_SENSOR_FAILING);
    assert(res.light_coverage_pct_24h == 0 && res.light_mlx_hours_24h == 0);
}

/*
 * test_light_window: the total is the last 24 complete hours. An hour
 * leaves at the hour, the current hour is apart, a constant light gives
 * the same total just before and after an hour boundary (no drop), and
 * a slot is reused after 72 hours.
 */
static void test_light_window(void)
{
    fresh(NULL);
    /* T0 is 1000 s, inside monotonic hour 0. */
    light_run(T0, T0 + 100 * S, 3600000);   /* 100 s: 100,000 mlx-h */
    /* After the long gap this reading covers only the 20 s cap, in
     * hour 23: +20,000 mlx-h. */
    assert(light(23 * H + 3599 * S, 3600000, 1) == PLANT_ANALYSIS_OK);
    assert(light(24 * H, 3600000, 1) == PLANT_ANALYSIS_OK);   /* 1 s */
    eval(24 * H);   /* complete hours 0..23; hour 24 is current */
    assert(res.light_mlx_hours_24h == 120000);
    assert(res.light_mlx_hours_this_hour == 1000);
    eval(25 * H);   /* complete hours 1..24: hour 0 has left */
    assert(res.light_mlx_hours_24h == 21000);
    assert(res.light_mlx_hours_this_hour == 0);

    /* Constant 45 lx for 30 h: 1 s before and 1 s after the 30 h
     * boundary both give 24 full hours, 1,080,000 mlx-h, 100%. */
    fresh(NULL);
    light_run(10 * S, 30 * H - 10 * S, 45000);
    eval(30 * H - S);
    assert(res.light_mlx_hours_24h == 1080000);
    assert(res.light_coverage_pct_24h == 100);
    assert(light(30 * H, 45000, 1) == PLANT_ANALYSIS_OK);
    eval(30 * H + S);
    assert(res.light_mlx_hours_24h == 1080000);
    assert(res.light_coverage_pct_24h == 100);

    /* Hour 72 reuses hour 0's slot: only hour 72's light is in it. */
    fresh(NULL);
    light_run(T0, T0 + 100 * S, 3600000);    /* hour 0, slot 0 */
    assert(light(72 * H + 10 * S, 3600000, 1) == PLANT_ANALYSIS_OK);
    eval(73 * H);   /* hours 49..72: the 20 s cap of hour 72 only */
    assert(res.light_mlx_hours_24h == 20000);
}

/* test_light_coverage: 80% exactly is enough data, 79.99% is not. */
static void test_light_coverage(void)
{
    /* 69,120 s is 80% of 24 h. */
    fresh(NULL);
    eval_next_hour(cover(LT, 69120, 1000), 1000);
    assert(res.light_coverage_pct_24h == 80);
    assert(res.light == PLANT_LIGHT_TARGET_UNSET);
    assert(!res.light_low_days_known);
    assert(res.light_days_judged == 1);

    fresh(NULL);
    eval_next_hour(cover(LT, 69110, 1000), 1000);
    assert(res.light_coverage_pct_24h == 79);
    assert(res.light == PLANT_LIGHT_INSUFFICIENT_DATA);
    assert(res.light_days_judged == 0);
}

/* test_light_target: ENOUGH and LOW at the exact boundary, saturation,
 * and low days over three periods. The targets are SIMULATED settings:
 * no plant has been chosen. */
static void test_light_target(void)
{
    plant_analysis_config c;
    uint64_t last;

    plant_analysis_default_config(&c);
    c.light_target_set = 1;
    c.light_target_lux_hours_per_day = 1000;

    /* 69,120 s at 52,084 mlx = 1000.0128 lux-hours: ENOUGH. */
    fresh(&c);
    eval_next_hour(cover(LT, 69120, 52084), 52084);
    assert(res.light == PLANT_LIGHT_ENOUGH);
    assert(res.light_low_days_known && res.light_low_days == 0);

    /* Exactly the target: 72,000 s at 50,000 mlx = 1000 lux-hours. */
    fresh(&c);
    eval_next_hour(cover(LT, 72000, 50000), 50000);
    assert(res.light_mlx_hours_24h == 1000000);
    assert(res.light == PLANT_LIGHT_ENOUGH);

    /* 52,083 mlx = 999.99 lux-hours: LOW. */
    fresh(&c);
    eval_next_hour(cover(LT, 69120, 52083), 52083);
    assert(res.light == PLANT_LIGHT_LOW);
    assert(res.light_low_days == 1 && res.light_days_judged == 1);

    /* A saturated day that still meets the target is ENOUGH. */
    fresh(&c);
    last = cover(LT, 69120, 52084);
    assert(light(last + 10 * S, PLANT_LIGHT_SATURATED_MLX, 1)
           == PLANT_ANALYSIS_OK);
    eval_next_hour(last + 10 * S, 52084);
    assert(res.light_saturated_24h == 1);
    assert(res.light == PLANT_LIGHT_ENOUGH);

    /* Saturated and below a high target: only a lower bound. */
    c.light_target_lux_hours_per_day = 2000000;
    fresh(&c);
    last = cover(LT, 69120, 1000);
    assert(light(last + 10 * S, PLANT_LIGHT_SATURATED_MLX, 1)
           == PLANT_ANALYSIS_OK);
    eval_next_hour(last + 10 * S, 1000);
    assert(res.light_saturated_24h == 1);
    assert(res.light == PLANT_LIGHT_LOWER_BOUND);
    assert(res.light_low_days == 0);   /* not counted as low */

    /* Three periods: hours 0-23 bright, 24-47 and 48-71 dim. */
    c.light_target_lux_hours_per_day = 1000;
    fresh(&c);
    light_run(10 * S, 24 * H - 10 * S, 100000);   /* ~2400 lux-hours */
    light_run(24 * H, 48 * H - 10 * S, 10000);    /* ~240 */
    light_run(48 * H, 72 * H - 10 * S, 10000);
    assert(light(72 * H, 10000, 1) == PLANT_ANALYSIS_OK);
    eval(72 * H);   /* periods: hours 48-71, 24-47, 0-23 */
    assert(res.light == PLANT_LIGHT_LOW);
    assert(res.light_days_judged == 3);
    assert(res.light_low_days == 2);
}

/* test_combine: every rule of the advice table. */
static void test_combine(void)
{
    plant_light_verdict l;
    plant_soil_state s;
    plant_soil_trend t;

    /* DRY soil gives WATER while light is still collecting (the normal
     * case for about 19 h after every hub start). */
    assert(plant_analysis_combine(PLANT_LIGHT_INSUFFICIENT_DATA,
           PLANT_SOIL_DRY, PLANT_TREND_STABLE, 1) == PLANT_ADVICE_WATER);
    assert(plant_analysis_combine(PLANT_LIGHT_INSUFFICIENT_DATA,
           PLANT_SOIL_DRY, PLANT_TREND_UNKNOWN, 1) == PLANT_ADVICE_WATER);

    /* Rule order, one cell each. */
    assert(plant_analysis_combine(PLANT_LIGHT_UNAVAILABLE,
           PLANT_SOIL_UNAVAILABLE, PLANT_TREND_UNKNOWN, 0)
           == PLANT_ADVICE_NO_DATA);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH, PLANT_SOIL_NEAR_AIR,
           PLANT_TREND_UNKNOWN, 0) == PLANT_ADVICE_CHECK_SOIL_PROBE);
    assert(plant_analysis_combine(PLANT_LIGHT_LOW, PLANT_SOIL_AT_MOIST_REF,
           PLANT_TREND_STABLE, 0) == PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST);
    assert(plant_analysis_combine(PLANT_LIGHT_LOW, PLANT_SOIL_DRY,
           PLANT_TREND_STABLE, 1) == PLANT_ADVICE_LOW_LIGHT_SOIL_DRY);
    assert(plant_analysis_combine(PLANT_LIGHT_LOW, PLANT_SOIL_BELOW_MOIST_REF,
           PLANT_TREND_STABLE, 0) == PLANT_ADVICE_LOW_LIGHT);
    assert(plant_analysis_combine(PLANT_LIGHT_LOW, PLANT_SOIL_UNAVAILABLE,
           PLANT_TREND_UNKNOWN, 0) == PLANT_ADVICE_LOW_LIGHT);
    assert(plant_analysis_combine(PLANT_LIGHT_TARGET_UNSET, PLANT_SOIL_DRY,
           PLANT_TREND_STABLE, 1) == PLANT_ADVICE_WATER);
    assert(plant_analysis_combine(PLANT_LIGHT_LOWER_BOUND,
           PLANT_SOIL_AT_MOIST_REF, PLANT_TREND_STABLE, 0)
           == PLANT_ADVICE_LIGHT_SATURATED);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH, PLANT_SOIL_AT_MOIST_REF,
           PLANT_TREND_STABLE, 0) == PLANT_ADVICE_LIGHT_OK_SOIL_OK);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH,
           PLANT_SOIL_BELOW_MOIST_REF, PLANT_TREND_RISING, 1)
           == PLANT_ADVICE_LIGHT_OK_SOIL_OK);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH, PLANT_SOIL_AT_MOIST_REF,
           PLANT_TREND_DRYING, 0) == PLANT_ADVICE_LIGHT_OK_SOIL_DRYING);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH,
           PLANT_SOIL_BELOW_MOIST_REF, PLANT_TREND_DRYING, 0)
           == PLANT_ADVICE_LIGHT_OK_SOIL_DRYING);
    assert(plant_analysis_combine(PLANT_LIGHT_UNAVAILABLE,
           PLANT_SOIL_AT_MOIST_REF, PLANT_TREND_STABLE, 0)
           == PLANT_ADVICE_SOIL_ONLY);
    assert(plant_analysis_combine(PLANT_LIGHT_UNAVAILABLE,
           PLANT_SOIL_COLLECTING, PLANT_TREND_UNKNOWN, 0)
           == PLANT_ADVICE_SOIL_ONLY);
    assert(plant_analysis_combine(PLANT_LIGHT_TARGET_UNSET,
           PLANT_SOIL_UNAVAILABLE, PLANT_TREND_UNKNOWN, 0)
           == PLANT_ADVICE_LIGHT_ONLY);
    assert(plant_analysis_combine(PLANT_LIGHT_INSUFFICIENT_DATA,
           PLANT_SOIL_AT_MOIST_REF, PLANT_TREND_STABLE, 0)
           == PLANT_ADVICE_COLLECTING);
    assert(plant_analysis_combine(PLANT_LIGHT_TARGET_UNSET,
           PLANT_SOIL_COLLECTING, PLANT_TREND_UNKNOWN, 0)
           == PLANT_ADVICE_COLLECTING);
    assert(plant_analysis_combine(PLANT_LIGHT_TARGET_UNSET,
           PLANT_SOIL_AT_MOIST_REF, PLANT_TREND_STABLE, 0)
           == PLANT_ADVICE_UNCALIBRATED);
    assert(plant_analysis_combine(PLANT_LIGHT_ENOUGH,
           PLANT_SOIL_BELOW_MOIST_REF, PLANT_TREND_STABLE, 0)
           == PLANT_ADVICE_UNCALIBRATED);

    /* Invariants over every cell. */
    for (l = PLANT_LIGHT_UNAVAILABLE; l <= PLANT_LIGHT_ENOUGH; l++) {
        for (s = PLANT_SOIL_UNAVAILABLE; s <= PLANT_SOIL_AT_MOIST_REF; s++) {
            for (t = PLANT_TREND_UNKNOWN; t <= PLANT_TREND_RISING; t++) {
                int dry_set;

                for (dry_set = 0; dry_set <= 1; dry_set++) {
                    plant_advice a;

                    if (s == PLANT_SOIL_DRY && !dry_set) {
                        continue;   /* cannot happen */
                    }
                    a = plant_analysis_combine(l, s, t, dry_set);
                    assert(strcmp(plant_advice_name(a), "UNKNOWN") != 0);
                    /* Water only for a soil at or below a set dry point. */
                    if (a == PLANT_ADVICE_WATER ||
                        a == PLANT_ADVICE_LOW_LIGHT_SOIL_DRY) {
                        assert(s == PLANT_SOIL_DRY && dry_set);
                    }
                    /* Low-light advice only from a LOW verdict. */
                    if (a == PLANT_ADVICE_LOW_LIGHT ||
                        a == PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST ||
                        a == PLANT_ADVICE_LOW_LIGHT_SOIL_DRY) {
                        assert(l == PLANT_LIGHT_LOW);
                    }
                    /* "Light OK" only from an ENOUGH verdict. */
                    if (a == PLANT_ADVICE_LIGHT_OK_SOIL_OK ||
                        a == PLANT_ADVICE_LIGHT_OK_SOIL_DRYING) {
                        assert(l == PLANT_LIGHT_ENOUGH);
                    }
                    /* Moist soil is never a reason to water. */
                    if (s == PLANT_SOIL_AT_MOIST_REF) {
                        assert(a != PLANT_ADVICE_WATER);
                    }
                    /* Without a target, light is never judged. */
                    if (l == PLANT_LIGHT_TARGET_UNSET) {
                        assert(a != PLANT_ADVICE_LIGHT_OK_SOIL_OK &&
                               a != PLANT_ADVICE_LOW_LIGHT);
                    }
                }
            }
        }
    }
}

/* test_end_to_end: the defaults on a live-like start (SIMULATED values
 * near the measured ones), then the probe pulled out into air. */
static void test_end_to_end(void)
{
    uint64_t t;

    fresh(NULL);
    for (t = T0; t <= T0 + 300 * S; t += 10 * S) {
        assert(light(t, 336000, 1) == PLANT_ANALYSIS_OK);
        if ((t - T0) % (60 * S) == 0) {
            assert(soil(t, 850, 1) == PLANT_ANALYSIS_OK);
        }
    }
    eval(T0 + 300 * S);
    assert(res.light_status == PLANT_SENSOR_OK);
    assert(res.soil_status == PLANT_SENSOR_OK);
    assert(res.light == PLANT_LIGHT_INSUFFICIENT_DATA);
    assert(res.soil == PLANT_SOIL_AT_MOIST_REF);
    assert(res.advice == PLANT_ADVICE_COLLECTING);

    /* Probe in air: three readings near 322 replace the median. */
    for (t = T0 + 360 * S; t <= T0 + 480 * S; t += 60 * S) {
        assert(soil(t, 322, 1) == PLANT_ANALYSIS_OK);
        assert(light(t, 336000, 1) == PLANT_ANALYSIS_OK);
    }
    eval(T0 + 480 * S);
    assert(res.soil == PLANT_SOIL_NEAR_AIR);
    assert(res.advice == PLANT_ADVICE_CHECK_SOIL_PROBE);

    /* Soil sensor gone: light-only advice keeps going. */
    for (t = T0 + 490 * S; t <= T0 + 700 * S; t += 10 * S) {
        assert(light(t, 336000, 1) == PLANT_ANALYSIS_OK);
    }
    eval(T0 + 700 * S);
    assert(res.soil_status == PLANT_SENSOR_STALE);
    assert(res.advice == PLANT_ADVICE_LIGHT_ONLY);
}

/*
 * test_moisture_estimate: the provisional estimate at every band edge,
 * its rounding and clamping, and nothing without a median. The band
 * never sets the soil state: with the threshold unset there is no DRY
 * state and no WATER at any band, and with the default threshold DRY
 * follows the median alone.
 */
static void test_moisture_estimate(void)
{
    plant_analysis_config c;
    static const uint32_t counts[] = {
        0, 299, 300, 399, 400, 500, 501, 599, 600, 650, 749, 750, 849, 850,
        949, 950, 1000, 4095 };
    /* round((counts - 300) x 100 / 700), clamped to 0..100 */
    static const uint32_t pct[] = {
        0, 0, 0, 14, 14, 29, 29, 43, 43, 50, 64, 64, 78, 79, 93, 93, 100,
        100 };
    static const plant_moisture_band band[] = {
        PLANT_MOISTURE_VERY_DRY, PLANT_MOISTURE_VERY_DRY,
        PLANT_MOISTURE_VERY_DRY, PLANT_MOISTURE_VERY_DRY,
        PLANT_MOISTURE_NEEDS_WATER, PLANT_MOISTURE_NEEDS_WATER,
        PLANT_MOISTURE_GETTING_DRY, PLANT_MOISTURE_GETTING_DRY,
        PLANT_MOISTURE_GETTING_DRY, PLANT_MOISTURE_GETTING_DRY,
        PLANT_MOISTURE_GETTING_DRY, PLANT_MOISTURE_HEALTHY_DAMP,
        PLANT_MOISTURE_HEALTHY_DAMP, PLANT_MOISTURE_MOIST,
        PLANT_MOISTURE_MOIST, PLANT_MOISTURE_VERY_WET,
        PLANT_MOISTURE_VERY_WET, PLANT_MOISTURE_VERY_WET };
    unsigned i;
    int dry;

    for (dry = 0; dry <= 1; dry++) {
        plant_analysis_default_config(&c);
        c.soil_dry_threshold_set = dry;
        for (i = 0; i < sizeof counts / sizeof counts[0]; i++) {
            int expect_dry = dry && counts[i] > 352 && counts[i] <= 500;

            fresh(&c);
            soil3(T0, counts[i]);
            eval(T0);
            assert(res.soil_moisture_have);
            assert(res.soil_moisture_estimate_pct == pct[i]);
            assert(res.soil_moisture_band == band[i]);
            assert(!res.soil_estimate_refs_measured);
            assert(res.soil_dry_threshold_set == dry);
            /* DRY and WATER come from the median and the threshold,
             * never from the band. */
            assert((res.soil == PLANT_SOIL_DRY) == expect_dry);
            assert((res.advice == PLANT_ADVICE_WATER) == expect_dry);
        }
    }

    /* The median is classified, not one reading: 380, 900, 905 -> 900. */
    fresh(NULL);
    assert(soil(T0 - 2 * S, 380, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - S, 900, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 905, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil_median_counts == 900);
    assert(res.soil_moisture_band == PLANT_MOISTURE_MOIST);
    assert(res.soil_moisture_estimate_pct == 86);   /* 600 x 100 / 700 */

    /* No estimate without a median, or from a sensor that is not OK. */
    fresh(NULL);
    eval(T0);
    assert(!res.soil_moisture_have);
    assert(res.soil_moisture_band == PLANT_MOISTURE_NONE);
    soil3(T0, 850);
    assert(soil(T0 + S, 850, 0) == PLANT_ANALYSIS_OK);   /* stale later */
    eval(T0 + 200 * S);
    assert(res.soil_status == PLANT_SENSOR_STALE);
    assert(!res.soil_moisture_have);
    fresh(NULL);
    assert(soil(T0 - S, 850, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 850, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil == PLANT_SOIL_COLLECTING);
    assert(!res.soil_moisture_have);

    /* Other ends (SIMULATED settings, not measured): the percentage
     * follows them, rounding half up; measured is copied through. */
    plant_analysis_default_config(&c);
    c.soil_estimate_dry_ref_counts = 300;
    c.soil_estimate_wet_ref_counts = 500;
    c.soil_estimate_refs_measured = 1;
    fresh(&c);
    soil3(T0, 301);   /* 0.5% */
    eval(T0);
    assert(res.soil_moisture_estimate_pct == 1);
    assert(res.soil_estimate_refs_measured);
    fresh(&c);
    soil3(T0, 600);
    eval(T0);
    assert(res.soil_moisture_estimate_pct == 100);
}

/*
 * test_estimate_changes_no_advice: the estimate's settings never change
 * a decision. The same SIMULATED readings with very different estimate
 * ends give the same soil state, trend, light verdict, advice and
 * settings, with and without a dry threshold (a SIMULATED setting, not
 * a measured dry point), so DRY and WATER can occur and are compared.
 */
static void test_estimate_changes_no_advice(void)
{
    static const uint32_t counts[] = {
        0, 322, 352, 353, 399, 400, 500, 599, 600, 601, 700, 749, 750,
        794, 795, 849, 850, 949, 950, 1000, 4095 };
    plant_analysis_result base;
    plant_analysis_config def;
    plant_analysis_config other;
    unsigned i;
    int dry;
    int saw_water = 0;
    int saw_drying = 0;

    for (dry = 0; dry <= 1; dry++) {
        plant_analysis_default_config(&def);
        def.soil_dry_threshold_set = dry;
        def.soil_dry_threshold_counts = 600;
        memcpy(&other, &def, sizeof other);
        other.soil_estimate_dry_ref_counts = 0;
        other.soil_estimate_wet_ref_counts = 4095;
        other.soil_estimate_refs_measured = 1;
        for (i = 0; i < sizeof counts / sizeof counts[0]; i++) {
            /* Full medians 1 h apart give a trend; light covers a day. */
            fresh(&def);
            light_run(T0, T0 + 25 * H, 336000);
            soil5(T0 + 24 * H, 850);
            eval(T0 + 24 * H);
            soil5(T0 + 25 * H, counts[i]);
            eval(T0 + 25 * H);
            memcpy(&base, &res, sizeof base);

            fresh(&other);
            light_run(T0, T0 + 25 * H, 336000);
            soil5(T0 + 24 * H, 850);
            eval(T0 + 24 * H);
            soil5(T0 + 25 * H, counts[i]);
            eval(T0 + 25 * H);

            assert(base.soil_readings_used == PLANT_SOIL_WINDOW_READINGS);
            assert(base.trend_have);
            assert(res.soil == base.soil);
            assert(res.trend == base.trend);
            assert(res.trend_have == base.trend_have);
            assert(res.light == base.light);
            assert(res.advice == base.advice);
            assert(res.soil_median_counts == base.soil_median_counts);
            assert(res.soil_dry_threshold_set == base.soil_dry_threshold_set);
            assert(res.light_target_set == base.light_target_set);
            /* Only the estimate itself may differ. */
            assert(res.soil_moisture_band == base.soil_moisture_band);
            assert(!base.soil_estimate_refs_measured &&
                   res.soil_estimate_refs_measured);
            if (base.advice == PLANT_ADVICE_WATER) {
                saw_water = 1;
            }
            if (base.trend == PLANT_TREND_DRYING) {
                saw_drying = 1;
            }
            /* Without a dry threshold there is never a watering
             * instruction, whatever the band says. */
            if (!dry) {
                assert(base.soil != PLANT_SOIL_DRY);
                assert(base.advice != PLANT_ADVICE_WATER);
            }
        }
    }
    assert(saw_water);    /* the comparison covered WATER */
    assert(saw_drying);   /* and a trend beyond noise */
}

/*
 * test_default_watering: with the default settings, every soil median
 * from 0 to 1000 counts: CHECK_SOIL_PROBE at or below 352 (the probe may
 * be in air), WATER from 353 to 500, and no watering advice from 501 up.
 * The bands match: VERY_DRY under 400, NEEDS_WATER 400-500, GETTING_DRY
 * 501-749. Readings are SIMULATED values, not measurements.
 */
static void test_default_watering(void)
{
    uint32_t v;

    for (v = 0; v <= 1000; v++) {
        fresh(NULL);
        soil3(T0, v);
        eval(T0);
        assert(res.soil_median_counts == v);
        if (v <= 352) {
            assert(res.soil == PLANT_SOIL_NEAR_AIR);
            assert(res.advice == PLANT_ADVICE_CHECK_SOIL_PROBE);
        } else if (v <= 500) {
            assert(res.soil == PLANT_SOIL_DRY);
            assert(res.advice == PLANT_ADVICE_WATER);
        } else {
            assert(res.soil != PLANT_SOIL_DRY);
            assert(res.advice != PLANT_ADVICE_WATER);
            assert(res.advice != PLANT_ADVICE_LOW_LIGHT_SOIL_DRY);
        }
        if (v < 400) {
            assert(res.soil_moisture_band == PLANT_MOISTURE_VERY_DRY);
        } else if (v <= 500) {
            assert(res.soil_moisture_band == PLANT_MOISTURE_NEEDS_WATER);
        } else if (v <= 749) {
            assert(res.soil_moisture_band == PLANT_MOISTURE_GETTING_DRY);
        } else {
            assert(res.soil_moisture_band != PLANT_MOISTURE_VERY_DRY &&
                   res.soil_moisture_band != PLANT_MOISTURE_NEEDS_WATER &&
                   res.soil_moisture_band != PLANT_MOISTURE_GETTING_DRY);
        }
    }

    /* The smoothed median decides, not one reading: one dry reading
     * among moist ones gives no watering advice ... */
    fresh(NULL);
    assert(soil(T0 - 2 * S, 450, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - S, 820, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 830, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil_median_counts == 820);
    assert(res.advice != PLANT_ADVICE_WATER);
    /* ... and fewer than 3 recent readings give no soil verdict. */
    fresh(NULL);
    assert(soil(T0 - S, 450, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 450, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil == PLANT_SOIL_COLLECTING);
    assert(res.advice != PLANT_ADVICE_WATER);

    /* The median decides: 3 dry readings of 5 give WATER. */
    fresh(NULL);
    assert(soil(T0 - 4 * S, 850, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - 3 * S, 450, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - 2 * S, 860, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0 - S, 455, 1) == PLANT_ANALYSIS_OK);
    assert(soil(T0, 460, 1) == PLANT_ANALYSIS_OK);
    eval(T0);
    assert(res.soil_readings_used == 5);
    assert(res.soil_median_counts == 460);
    assert(res.advice == PLANT_ADVICE_WATER);

    /* An hour after the hub starts, light is still collecting, and dry
     * soil gives WATER, not COLLECTING. */
    fresh(NULL);
    light_run(T0, T0 + H, 336000);
    soil3(T0 + H, 450);
    eval(T0 + H);
    assert(res.light_status == PLANT_SENSOR_OK);
    assert(res.light == PLANT_LIGHT_INSUFFICIENT_DATA);
    assert(res.soil == PLANT_SOIL_DRY);
    assert(res.advice == PLANT_ADVICE_WATER);
    /* ... and moist soil at the same time is still COLLECTING. */
    fresh(NULL);
    light_run(T0, T0 + H, 336000);
    soil3(T0 + H, 850);
    eval(T0 + H);
    assert(res.advice == PLANT_ADVICE_COLLECTING);

    /* With a day of light and no light target, dry soil still gives
     * WATER, and the probe in air still gives CHECK_SOIL_PROBE. */
    fresh(NULL);
    light_run(T0, T0 + 25 * H, 336000);
    soil3(T0 + 25 * H, 480);
    eval(T0 + 25 * H);
    assert(res.light == PLANT_LIGHT_TARGET_UNSET);
    assert(res.advice == PLANT_ADVICE_WATER);
    fresh(NULL);
    light_run(T0, T0 + 25 * H, 336000);
    soil3(T0 + 25 * H, 322);
    eval(T0 + 25 * H);
    assert(res.advice == PLANT_ADVICE_CHECK_SOIL_PROBE);
}

/* has_bad_char: 1 if s holds '=' or '"'. */
static int has_bad_char(const char *s)
{
    return strchr(s, '=') != NULL || strchr(s, '"') != NULL;
}

/* test_notes: every note exists, is safe for key=value logs, and says
 * the right thing about calibration. */
static void test_notes(void)
{
    int i;

    for (i = PLANT_LIGHT_UNAVAILABLE; i <= PLANT_LIGHT_ENOUGH; i++) {
        const char *n = plant_light_note((plant_light_verdict)i);

        assert(n != NULL && n[0] != '\0' && !has_bad_char(n));
    }
    for (i = PLANT_SOIL_UNAVAILABLE; i <= PLANT_SOIL_AT_MOIST_REF; i++) {
        const char *a = plant_soil_note((plant_soil_state)i, 0);
        const char *b = plant_soil_note((plant_soil_state)i, 1);

        assert(a != NULL && a[0] != '\0' && !has_bad_char(a));
        assert(b != NULL && b[0] != '\0' && !has_bad_char(b));
    }
    for (i = PLANT_TREND_UNKNOWN; i <= PLANT_TREND_RISING; i++) {
        const char *n = plant_trend_note((plant_soil_trend)i);

        assert(n != NULL && !has_bad_char(n));
    }
    assert(strstr(plant_soil_note(PLANT_SOIL_AT_MOIST_REF, 0),
                  "not a sign of overwatering") != NULL);
    assert(strstr(plant_soil_note(PLANT_SOIL_BELOW_MOIST_REF, 0),
                  "not calibrated") != NULL);
    assert(strstr(plant_light_note(PLANT_LIGHT_TARGET_UNSET),
                  "no daily light target") != NULL);
    for (i = PLANT_MOISTURE_NONE; i <= PLANT_MOISTURE_VERY_WET; i++) {
        const char *n = plant_moisture_note((plant_moisture_band)i);

        assert(n != NULL && !has_bad_char(n));
        if (i != PLANT_MOISTURE_NONE) {
            assert(strstr(n, "Estimate") != NULL);
        }
    }
    assert(strstr(plant_moisture_note(PLANT_MOISTURE_VERY_WET),
                  "not a sign of overwatering") != NULL);
    assert(strstr(plant_moisture_note(PLANT_MOISTURE_VERY_WET),
                  "overwatered") == NULL);
    assert(strstr(plant_moisture_note(PLANT_MOISTURE_NEEDS_WATER),
                  "approximate") != NULL);
    assert(strstr(plant_moisture_note(PLANT_MOISTURE_VERY_DRY),
                  "approximate") != NULL);
    assert(strstr(plant_moisture_note(PLANT_MOISTURE_VERY_DRY),
                  "check the probe") != NULL);
    assert(strstr(plant_soil_note(PLANT_SOIL_DRY, 1), "water the plant")
           != NULL);
}

/* test_names: stable names, and UNKNOWN out of range. */
static void test_names(void)
{
    assert(strcmp(plant_advice_name(PLANT_ADVICE_NO_DATA), "NO_DATA") == 0);
    assert(strcmp(plant_advice_name(PLANT_ADVICE_UNCALIBRATED),
                  "UNCALIBRATED") == 0);
    assert(strcmp(plant_advice_name(PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST),
                  "LOW_LIGHT_SOIL_MOIST") == 0);
    assert(strcmp(plant_advice_name((plant_advice)99), "UNKNOWN") == 0);
    assert(strcmp(plant_sensor_status_name(PLANT_SENSOR_FAILING),
                  "FAILING") == 0);
    assert(strcmp(plant_sensor_status_name((plant_sensor_status)99),
                  "UNKNOWN") == 0);
    assert(strcmp(plant_light_verdict_name(PLANT_LIGHT_TARGET_UNSET),
                  "TARGET_UNSET") == 0);
    assert(strcmp(plant_light_verdict_name((plant_light_verdict)99),
                  "UNKNOWN") == 0);
    assert(strcmp(plant_soil_state_name(PLANT_SOIL_AT_MOIST_REF),
                  "AT_MOIST_REF") == 0);
    assert(strcmp(plant_soil_state_name((plant_soil_state)99),
                  "UNKNOWN") == 0);
    assert(strcmp(plant_soil_trend_name(PLANT_TREND_DRYING), "DRYING") == 0);
    assert(strcmp(plant_soil_trend_name((plant_soil_trend)99),
                  "UNKNOWN") == 0);
    assert(strcmp(plant_moisture_band_name(PLANT_MOISTURE_NEEDS_WATER),
                  "NEEDS_WATER") == 0);
    assert(strcmp(plant_moisture_band_name(PLANT_MOISTURE_HEALTHY_DAMP),
                  "HEALTHY_DAMP") == 0);
    assert(strcmp(plant_moisture_band_name((plant_moisture_band)99),
                  "UNKNOWN") == 0);
}

/* main: run every SIMULATED analysis test; abort on the first failure. */
int main(void)
{
    test_defaults();
    test_bad_config();
    test_arguments();
    test_empty();
    test_ignored();
    test_soil_median();
    test_soil_noise();
    test_soil_states();
    test_sensor_status();
    test_trend();
    test_light_credit();
    test_light_window();
    test_light_coverage();
    test_light_target();
    test_combine();
    test_end_to_end();
    test_moisture_estimate();
    test_estimate_changes_no_advice();
    test_default_watering();
    test_notes();
    test_names();
    puts("SIMULATED plant analysis tests passed (hand-built records, fake "
         "monotonic times; no sensor, clock or file used)");
    return 0;
}
