#include "analysis/plant_analysis.h"

#include <string.h>

/*
 * Plant analysis: see analysis/plant_analysis.h for the rules. Integer
 * arithmetic only; no I/O, clock or heap.
 */

#define NS_PER_MS UINT64_C(1000000)
#define MS_PER_HOUR UINT64_C(3600000)
#define MLX_PER_LUX UINT64_C(1000)
/* The largest light target: keeps target x 1000 x 3,600,000 in 64 bits,
 * and is above the most a day could hold (54,612 lx x 24 h). */
#define LIGHT_TARGET_MAX_LUX_HOURS UINT64_C(2000000)

/* The moisture bands must stay in order with every one non-empty, even
 * if PLANT_SOIL_DRY_THRESHOLD_COUNTS (which sets GETTING_DRY) changes. */
_Static_assert(PLANT_MOISTURE_NEEDS_WATER_MIN_COUNTS <
               PLANT_MOISTURE_GETTING_DRY_MIN_COUNTS &&
               PLANT_MOISTURE_GETTING_DRY_MIN_COUNTS <
               PLANT_MOISTURE_HEALTHY_DAMP_MIN_COUNTS &&
               PLANT_MOISTURE_HEALTHY_DAMP_MIN_COUNTS <
               PLANT_MOISTURE_MOIST_MIN_COUNTS &&
               PLANT_MOISTURE_MOIST_MIN_COUNTS <
               PLANT_MOISTURE_VERY_WET_MIN_COUNTS,
               "moisture bands out of order or empty");

/* ---- settings ---- */

/* plant_analysis_default_config: see plant_analysis.h. */
void plant_analysis_default_config(plant_analysis_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof *cfg);
    /* Measured on 2026-12-03 (docs/reviews/M4-sensor-calibration-
     * results.md): probe in air 322.5 (n = 20, SD 1.1); probe in moist
     * soil 850.5 (n = 100, SD 31.9), reproduced after reinsertion. */
    cfg->soil_air_ref_counts = 322;
    cfg->soil_moist_ref_counts = 850;
    /* Air readings spread by about 1 count; soil never read below 795.
     * 30 counts above air is far from both. */
    cfg->soil_near_air_margin_counts = 30;
    /* A 5-reading median at SD 32 has an error of about 18 counts
     * (1.25 x 32 / sqrt 5); 3 x 18 = 55. */
    cfg->soil_moist_band_counts = 55;
    /* Two such medians differ by noise alone by up to about
     * 3 x 18 x sqrt 2 = 75 counts. */
    cfg->soil_trend_min_change_counts = 75;
    /* Team decision, 2026-12-09: water at or below 500 counts. Not a
     * measured dry-soil point (plant_analysis.h). It lies between the
     * NEAR_AIR bound (352) and the moist band (795), as config_ok
     * requires, so a probe in air still gives CHECK_SOIL_PROBE. */
    cfg->soil_dry_threshold_set = 1;
    cfg->soil_dry_threshold_counts = PLANT_SOIL_DRY_THRESHOLD_COUNTS;
    cfg->soil_dry_threshold_measured = 0;
    /* No plant chosen, so no light target. */
    cfg->light_target_set = 0;
    /* PROVISIONAL, not measured: the moisture estimate's ends, chosen by
     * the team on 2026-12-08 as reference values, not measured dry or wet
     * soil points. They drive the estimate only. */
    cfg->soil_estimate_dry_ref_counts = 300;
    cfg->soil_estimate_wet_ref_counts = 1000;
    cfg->soil_estimate_refs_measured = 0;
    /* The capture defaults (docs/design.md, proposed rates). */
    cfg->light_interval_ns = UINT64_C(10) * PLANT_NS_PER_S;
    cfg->soil_interval_ns = UINT64_C(60) * PLANT_NS_PER_S;
}

/* config_ok: 1 if the settings agree with each other. */
static int config_ok(const plant_analysis_config *c)
{
    uint64_t near_air_max;
    uint64_t moist_min;

    if (c->soil_moist_band_counts > c->soil_moist_ref_counts ||
        c->soil_trend_min_change_counts == 0 ||
        c->soil_estimate_wet_ref_counts <= c->soil_estimate_dry_ref_counts ||
        c->light_interval_ns == 0 || c->soil_interval_ns == 0) {
        return 0;
    }
    near_air_max = (uint64_t)c->soil_air_ref_counts +
                   c->soil_near_air_margin_counts;
    moist_min = (uint64_t)c->soil_moist_ref_counts -
                c->soil_moist_band_counts;
    if (near_air_max >= moist_min) {
        return 0;
    }
    if (c->soil_dry_threshold_measured && !c->soil_dry_threshold_set) {
        return 0;
    }
    if (c->soil_dry_threshold_set &&
        (c->soil_dry_threshold_counts <= near_air_max ||
         c->soil_dry_threshold_counts >= moist_min)) {
        return 0;
    }
    if (c->light_target_set &&
        (c->light_target_lux_hours_per_day == 0 ||
         c->light_target_lux_hours_per_day > LIGHT_TARGET_MAX_LUX_HOURS)) {
        return 0;
    }
    return 1;
}

/* plant_analysis_init: see plant_analysis.h. */
plant_analysis_status plant_analysis_init(plant_analysis *pa,
                                          const plant_analysis_config *cfg)
{
    plant_analysis_config def;

    if (pa == NULL) {
        return PLANT_ANALYSIS_ARGUMENT;
    }
    if (cfg == NULL) {
        plant_analysis_default_config(&def);
        cfg = &def;
    }
    if (!config_ok(cfg)) {
        return PLANT_ANALYSIS_BAD_CONFIG;
    }
    memset(pa, 0, sizeof *pa);
    memcpy(&pa->cfg, cfg, sizeof pa->cfg);
    return PLANT_ANALYSIS_OK;
}

/* ---- readings ---- */

/*
 * track_reading: update a sensor's track with one timed reading; 0 if it
 * is older than the last one (counted, not used).
 */
static int track_reading(plant_sensor_track *tr, const storage_record *rec,
                         int valid)
{
    if (tr->seen && rec->monotonic_ns < tr->last_mono_ns) {
        tr->out_of_order++;
        return 0;
    }
    tr->seen = 1;
    tr->last_mono_ns = rec->monotonic_ns;
    if (valid) {
        tr->have_valid = 1;
        tr->last_valid_mono_ns = rec->monotonic_ns;
        tr->last_valid_wall_ns = rec->wall_clock_ns;
        tr->last_valid_clock_untrusted =
            (rec->flags & STORAGE_FLAG_CLOCK_UNTRUSTED) != 0;
        tr->invalid_streak = 0;
        tr->valid++;
    } else {
        tr->invalid_streak++;
        tr->invalid++;
    }
    return 1;
}

/* add_light: credit one light reading to its hour slot. */
static void add_light(plant_analysis *pa, const storage_record *rec,
                      int valid, int had_previous, uint64_t previous_ns)
{
    uint64_t dt_ns = 0;
    uint64_t hour;
    uint64_t ms;
    plant_light_slot *slot;

    if (!valid) {
        return;   /* an invalid reading covers no time */
    }
    if (had_previous) {
        dt_ns = rec->monotonic_ns - previous_ns;
        if (dt_ns > PLANT_LIGHT_MAX_CREDIT_NS) {
            dt_ns = PLANT_LIGHT_MAX_CREDIT_NS;   /* never fill a gap */
        }
    }
    hour = rec->monotonic_ns / PLANT_LIGHT_SLOT_NS;
    slot = &pa->light_slots[hour % PLANT_LIGHT_SLOTS];
    if (slot->hour_plus_1 != hour + 1) {
        memset(slot, 0, sizeof *slot);   /* an hour 72 h old, or empty */
        slot->hour_plus_1 = hour + 1;
    }
    ms = dt_ns / NS_PER_MS;
    slot->mlx_ms += (uint64_t)rec->sensor_value * ms;
    slot->covered_ms += ms;
    if (rec->sensor_value >= PLANT_LIGHT_SATURATED_MLX) {
        slot->saturated++;
    }
}

/* add_soil: put one valid soil reading in the 5-reading ring. */
static void add_soil(plant_analysis *pa, const storage_record *rec)
{
    pa->soil_counts[pa->soil_next] = rec->sensor_value;
    pa->soil_mono_ns[pa->soil_next] = rec->monotonic_ns;
    pa->soil_next = (pa->soil_next + 1) % PLANT_SOIL_WINDOW_READINGS;
    if (pa->soil_used < PLANT_SOIL_WINDOW_READINGS) {
        pa->soil_used++;
    }
}

/* plant_analysis_add: see plant_analysis.h. */
plant_analysis_status plant_analysis_add(plant_analysis *pa,
                                         const storage_record *rec)
{
    int valid;

    if (pa == NULL || rec == NULL) {
        return PLANT_ANALYSIS_ARGUMENT;
    }
    valid = (rec->flags & STORAGE_FLAG_VALID) != 0;
    /* Only the monotonic time is used, so a reading whose wall-clock
     * read alone failed (TIME_UNAVAILABLE with a monotonic time) is
     * still placed. */
    if (rec->record_type == STORAGE_RECORD_TYPE_LIGHT) {
        int had_previous = pa->light.seen;
        uint64_t previous_ns = pa->light.last_mono_ns;

        if (rec->monotonic_ns == 0) {
            pa->light.untimed++;
            return PLANT_ANALYSIS_IGNORED;
        }
        if (valid && rec->sensor_value > PLANT_LIGHT_SATURATED_MLX) {
            pa->light.out_of_range++;
            return PLANT_ANALYSIS_IGNORED;
        }
        if (!track_reading(&pa->light, rec, valid)) {
            return PLANT_ANALYSIS_IGNORED;
        }
        add_light(pa, rec, valid, had_previous, previous_ns);
        return PLANT_ANALYSIS_OK;
    }
    if (rec->record_type == STORAGE_RECORD_TYPE_SOIL) {
        if (rec->monotonic_ns == 0) {
            pa->soil.untimed++;
            return PLANT_ANALYSIS_IGNORED;
        }
        if (valid && rec->sensor_value > PLANT_SOIL_MAX_VALID_COUNTS) {
            pa->soil.out_of_range++;
            return PLANT_ANALYSIS_IGNORED;
        }
        if (!track_reading(&pa->soil, rec, valid)) {
            return PLANT_ANALYSIS_IGNORED;
        }
        if (valid) {
            add_soil(pa, rec);
        }
        return PLANT_ANALYSIS_OK;
    }
    return PLANT_ANALYSIS_IGNORED;   /* START or anything else */
}

/* ---- evaluation ---- */

/* age_ns: now - then, or 0 if then is later (never negative). */
static uint64_t age_ns(uint64_t now, uint64_t then)
{
    return now > then ? now - then : 0;
}

/* sensor_status: NEVER_SEEN, FAILING, STALE or OK at now. */
static plant_sensor_status sensor_status(const plant_sensor_track *tr,
                                         uint64_t interval_ns, uint64_t now)
{
    if (!tr->seen) {
        return PLANT_SENSOR_NEVER_SEEN;
    }
    if (tr->invalid_streak >= PLANT_FAILING_STREAK) {
        return PLANT_SENSOR_FAILING;
    }
    if (!tr->have_valid ||
        age_ns(now, tr->last_valid_mono_ns) > PLANT_STALE_INTERVALS * interval_ns) {
        return PLANT_SENSOR_STALE;
    }
    return PLANT_SENSOR_OK;
}

/*
 * soil_median: the median of the ring's readings no older than
 * PLANT_SOIL_MAX_AGE_NS; *used is how many. 0 with fewer than
 * PLANT_SOIL_MIN_READINGS. An even count gives the lower-rounded mean
 * of the middle two.
 */
static int soil_median(const plant_analysis *pa, uint64_t now,
                       uint32_t *median, uint32_t *used)
{
    uint32_t v[PLANT_SOIL_WINDOW_READINGS];
    uint32_t n = 0;
    uint32_t i;

    for (i = 0; i < pa->soil_used; i++) {
        if (age_ns(now, pa->soil_mono_ns[i]) <= PLANT_SOIL_MAX_AGE_NS) {
            uint32_t x = pa->soil_counts[i];
            uint32_t j = n++;

            /* insertion sort of at most 5 values */
            while (j > 0 && v[j - 1] > x) {
                v[j] = v[j - 1];
                j--;
            }
            v[j] = x;
        }
    }
    *used = n;
    if (n < PLANT_SOIL_MIN_READINGS) {
        return 0;
    }
    *median = n % 2 ? v[n / 2]
                    : (uint32_t)(((uint64_t)v[n / 2 - 1] + v[n / 2]) / 2);
    return 1;
}

/* soil_state: the state of a median against the references. */
static plant_soil_state soil_state(const plant_analysis_config *c,
                                   uint32_t median)
{
    if ((uint64_t)median <=
        (uint64_t)c->soil_air_ref_counts + c->soil_near_air_margin_counts) {
        return PLANT_SOIL_NEAR_AIR;
    }
    if (c->soil_dry_threshold_set && median <= c->soil_dry_threshold_counts) {
        return PLANT_SOIL_DRY;
    }
    if (median >= c->soil_moist_ref_counts - c->soil_moist_band_counts) {
        return PLANT_SOIL_AT_MOIST_REF;
    }
    return PLANT_SOIL_BELOW_MOIST_REF;
}

/*
 * moisture_estimate_pct: the median on a line from the estimate's dry end
 * (0%) to its wet end (100%), rounded half up, clamped to 0-100.
 * config_ok makes wet > dry, so the span is never 0.
 */
static uint32_t moisture_estimate_pct(const plant_analysis_config *c,
                                      uint32_t median)
{
    uint64_t span = (uint64_t)c->soil_estimate_wet_ref_counts -
                    c->soil_estimate_dry_ref_counts;

    if (median <= c->soil_estimate_dry_ref_counts) {
        return 0;
    }
    if (median >= c->soil_estimate_wet_ref_counts) {
        return 100;
    }
    return (uint32_t)(((uint64_t)(median - c->soil_estimate_dry_ref_counts) *
                       100u + span / 2) / span);
}

/* moisture_band: the descriptive band of a median (plant_analysis.h). */
static plant_moisture_band moisture_band(uint32_t median)
{
    if (median >= PLANT_MOISTURE_VERY_WET_MIN_COUNTS) {
        return PLANT_MOISTURE_VERY_WET;
    }
    if (median >= PLANT_MOISTURE_MOIST_MIN_COUNTS) {
        return PLANT_MOISTURE_MOIST;
    }
    if (median >= PLANT_MOISTURE_HEALTHY_DAMP_MIN_COUNTS) {
        return PLANT_MOISTURE_HEALTHY_DAMP;
    }
    if (median >= PLANT_MOISTURE_GETTING_DRY_MIN_COUNTS) {
        return PLANT_MOISTURE_GETTING_DRY;
    }
    if (median >= PLANT_MOISTURE_NEEDS_WATER_MIN_COUNTS) {
        return PLANT_MOISTURE_NEEDS_WATER;
    }
    return PLANT_MOISTURE_VERY_DRY;
}

/*
 * soil_trend: against the newest history point 1 h to 80 min old.
 * 0 if there is none.
 */
static int soil_trend(const plant_analysis *pa, uint64_t now,
                      uint32_t median, plant_soil_trend *trend,
                      int64_t *per_hour)
{
    const plant_soil_point *best = NULL;
    uint64_t best_age = 0;
    uint32_t i;
    int64_t delta;
    int64_t bound = (int64_t)pa->cfg.soil_trend_min_change_counts;

    for (i = 0; i < pa->history_used; i++) {
        const plant_soil_point *p = &pa->history[i];
        uint64_t a = age_ns(now, p->mono_ns);

        if (a >= PLANT_SOIL_TREND_MIN_AGE_NS &&
            a <= PLANT_SOIL_TREND_MAX_AGE_NS &&
            (best == NULL || a < best_age)) {
            best = p;
            best_age = a;
        }
    }
    if (best == NULL) {
        return 0;
    }
    delta = (int64_t)median - (int64_t)best->median_counts;
    /* Every median is at most PLANT_SOIL_MAX_VALID_COUNTS (plant_analysis_add
     * refuses larger values), so |delta| < 2^12 and with 3600e9 < 2^42
     * the product stays below 2^54. best_age >= 1 h: no division by 0. */
    *per_hour = delta * (int64_t)(UINT64_C(3600) * PLANT_NS_PER_S) /
                (int64_t)best_age;
    *trend = delta <= -bound ? PLANT_TREND_DRYING
           : delta >= bound  ? PLANT_TREND_RISING
                             : PLANT_TREND_STABLE;
    return 1;
}

/* save_history: one median per PLANT_SOIL_HISTORY_PERIOD_NS. */
static void save_history(plant_analysis *pa, uint64_t now, uint32_t median)
{
    if (pa->history_used > 0 && now < pa->next_history_ns) {
        return;
    }
    pa->history[pa->history_next].mono_ns = now;
    pa->history[pa->history_next].median_counts = median;
    pa->history_next = (pa->history_next + 1) % PLANT_SOIL_HISTORY_SLOTS;
    if (pa->history_used < PLANT_SOIL_HISTORY_SLOTS) {
        pa->history_used++;
    }
    pa->next_history_ns = now + PLANT_SOIL_HISTORY_PERIOD_NS;
}

/* One 24-hour light period: its totals. */
typedef struct {
    uint64_t mlx_ms;
    uint64_t covered_ms;
    uint32_t saturated;
} light_period;

/*
 * light_hours: the slots for monotonic hours lo to hi, both included.
 */
static light_period light_hours(const plant_analysis *pa, uint64_t lo,
                                uint64_t hi)
{
    light_period p;
    uint32_t i;

    memset(&p, 0, sizeof p);
    for (i = 0; i < PLANT_LIGHT_SLOTS; i++) {
        const plant_light_slot *s = &pa->light_slots[i];

        if (s->hour_plus_1 != 0 && s->hour_plus_1 - 1 >= lo &&
            s->hour_plus_1 - 1 <= hi) {
            p.mlx_ms += s->mlx_ms;
            p.covered_ms += s->covered_ms;
            p.saturated += s->saturated;
        }
    }
    return p;
}

/*
 * light_sum: period k of complete hours (0 = the 24 complete hours just
 * before now's hour, 1 = the 24 before those, ...): hours cur - 24k - 24
 * to cur - 24k - 1. The current hour is never in a period. A period
 * that starts before boot holds only the hours that exist; one that
 * ends before boot is empty.
 */
static light_period light_sum(const plant_analysis *pa, uint64_t now,
                              uint32_t k)
{
    light_period empty;
    uint64_t cur = now / PLANT_LIGHT_SLOT_NS;
    uint64_t back = (uint64_t)k * PLANT_LIGHT_PERIOD_SLOTS + 1;
    uint64_t hi;
    uint64_t lo;

    if (cur < back) {
        memset(&empty, 0, sizeof empty);
        return empty;
    }
    hi = cur - back;
    lo = hi >= PLANT_LIGHT_PERIOD_SLOTS - 1 ? hi - (PLANT_LIGHT_PERIOD_SLOTS - 1)
                                            : 0;
    return light_hours(pa, lo, hi);
}

/* covered_enough: 1 if a period covers at least 80% of 24 h. */
static int covered_enough(const light_period *p)
{
    return p->covered_ms * 100u >=
           (uint64_t)PLANT_LIGHT_MIN_COVERAGE_PCT * PLANT_LIGHT_PERIOD_MS;
}

/* plant_analysis_evaluate: see plant_analysis.h. */
plant_analysis_status plant_analysis_evaluate(plant_analysis *pa,
                                              uint64_t now_ns,
                                              plant_analysis_result *out)
{
    const plant_analysis_config *c;
    light_period day[PLANT_LIGHT_PERIODS];
    uint64_t target_mlx_ms = 0;
    uint32_t k;

    if (pa == NULL || out == NULL) {
        return PLANT_ANALYSIS_ARGUMENT;
    }
    c = &pa->cfg;
    memset(out, 0, sizeof *out);
    out->light_target_set = c->light_target_set;
    out->soil_dry_threshold_set = c->soil_dry_threshold_set;
    out->soil_dry_threshold_measured = c->soil_dry_threshold_measured;
    out->soil_estimate_refs_measured = c->soil_estimate_refs_measured;
    out->light_status = sensor_status(&pa->light, c->light_interval_ns, now_ns);
    out->soil_status = sensor_status(&pa->soil, c->soil_interval_ns, now_ns);

    /* Soil: a median, state and trend only from an OK sensor. */
    out->soil = PLANT_SOIL_UNAVAILABLE;
    out->trend = PLANT_TREND_UNKNOWN;
    if (out->soil_status == PLANT_SENSOR_OK) {
        out->soil_have_median = soil_median(pa, now_ns,
                                            &out->soil_median_counts,
                                            &out->soil_readings_used);
        if (!out->soil_have_median) {
            out->soil = PLANT_SOIL_COLLECTING;
        } else {
            out->soil = soil_state(c, out->soil_median_counts);
            /* Reported only: no state or advice depends on it. */
            out->soil_moisture_have = 1;
            out->soil_moisture_estimate_pct =
                moisture_estimate_pct(c, out->soil_median_counts);
            out->soil_moisture_band = moisture_band(out->soil_median_counts);
            /* The trend bound assumes 5-reading medians at both ends. */
            if (out->soil_readings_used == PLANT_SOIL_WINDOW_READINGS) {
                out->trend_have =
                    soil_trend(pa, now_ns, out->soil_median_counts,
                               &out->trend, &out->soil_trend_counts_per_hour);
                save_history(pa, now_ns, out->soil_median_counts);
            }
        }
    }

    /* Light: totals are reported whatever the sensor's state. */
    for (k = 0; k < PLANT_LIGHT_PERIODS; k++) {
        day[k] = light_sum(pa, now_ns, k);
    }
    out->light_mlx_hours_24h = day[0].mlx_ms / MS_PER_HOUR;
    out->light_coverage_pct_24h =
        (uint32_t)(day[0].covered_ms * 100u / PLANT_LIGHT_PERIOD_MS);
    out->light_saturated_24h = day[0].saturated;
    {
        uint64_t cur = now_ns / PLANT_LIGHT_SLOT_NS;
        light_period now_hour = light_hours(pa, cur, cur);

        out->light_mlx_hours_this_hour = now_hour.mlx_ms / MS_PER_HOUR;
    }
    if (c->light_target_set) {
        target_mlx_ms = c->light_target_lux_hours_per_day * MLX_PER_LUX *
                        MS_PER_HOUR;
        out->light_low_days_known = 1;
    }
    for (k = 0; k < PLANT_LIGHT_PERIODS; k++) {
        if (!covered_enough(&day[k])) {
            continue;
        }
        out->light_days_judged++;
        if (c->light_target_set && day[k].mlx_ms < target_mlx_ms &&
            day[k].saturated == 0) {
            out->light_low_days++;   /* a saturated day is only a bound */
        }
    }
    if (out->light_status != PLANT_SENSOR_OK) {
        out->light = PLANT_LIGHT_UNAVAILABLE;
    } else if (!covered_enough(&day[0])) {
        out->light = PLANT_LIGHT_INSUFFICIENT_DATA;
    } else if (!c->light_target_set) {
        out->light = PLANT_LIGHT_TARGET_UNSET;
    } else if (day[0].mlx_ms >= target_mlx_ms) {
        out->light = PLANT_LIGHT_ENOUGH;
    } else if (day[0].saturated > 0) {
        out->light = PLANT_LIGHT_LOWER_BOUND;
    } else {
        out->light = PLANT_LIGHT_LOW;
    }

    out->advice = plant_analysis_combine(out->light, out->soil, out->trend,
                                         c->soil_dry_threshold_set);
    return PLANT_ANALYSIS_OK;
}

/* plant_analysis_combine: see plant_analysis.h (rules 1-13). */
plant_advice plant_analysis_combine(plant_light_verdict light,
                                    plant_soil_state soil,
                                    plant_soil_trend trend,
                                    int dry_threshold_set)
{
    int soil_known = soil == PLANT_SOIL_AT_MOIST_REF ||
                     soil == PLANT_SOIL_BELOW_MOIST_REF;

    if (light == PLANT_LIGHT_UNAVAILABLE && soil == PLANT_SOIL_UNAVAILABLE) {
        return PLANT_ADVICE_NO_DATA;
    }
    if (soil == PLANT_SOIL_NEAR_AIR) {
        return PLANT_ADVICE_CHECK_SOIL_PROBE;
    }
    if (light == PLANT_LIGHT_LOW) {
        if (soil == PLANT_SOIL_AT_MOIST_REF) {
            return PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST;
        }
        if (soil == PLANT_SOIL_DRY) {
            return PLANT_ADVICE_LOW_LIGHT_SOIL_DRY;
        }
        return PLANT_ADVICE_LOW_LIGHT;
    }
    if (soil == PLANT_SOIL_DRY) {
        return PLANT_ADVICE_WATER;
    }
    if (light == PLANT_LIGHT_LOWER_BOUND) {
        return PLANT_ADVICE_LIGHT_SATURATED;
    }
    if (light == PLANT_LIGHT_ENOUGH) {
        if (trend == PLANT_TREND_DRYING && soil_known) {
            return PLANT_ADVICE_LIGHT_OK_SOIL_DRYING;
        }
        if (soil == PLANT_SOIL_AT_MOIST_REF ||
            (soil == PLANT_SOIL_BELOW_MOIST_REF && dry_threshold_set)) {
            return PLANT_ADVICE_LIGHT_OK_SOIL_OK;
        }
    }
    if (light == PLANT_LIGHT_UNAVAILABLE) {
        return PLANT_ADVICE_SOIL_ONLY;
    }
    if (soil == PLANT_SOIL_UNAVAILABLE) {
        return PLANT_ADVICE_LIGHT_ONLY;
    }
    if (light == PLANT_LIGHT_INSUFFICIENT_DATA ||
        soil == PLANT_SOIL_COLLECTING) {
        return PLANT_ADVICE_COLLECTING;
    }
    return PLANT_ADVICE_UNCALIBRATED;
}

/* ---- names and notes ---- */

/* plant_advice_name: see plant_analysis.h. */
const char *plant_advice_name(plant_advice a)
{
    switch (a) {
    case PLANT_ADVICE_NO_DATA: return "NO_DATA";
    case PLANT_ADVICE_CHECK_SOIL_PROBE: return "CHECK_SOIL_PROBE";
    case PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST: return "LOW_LIGHT_SOIL_MOIST";
    case PLANT_ADVICE_LOW_LIGHT_SOIL_DRY: return "LOW_LIGHT_SOIL_DRY";
    case PLANT_ADVICE_LOW_LIGHT: return "LOW_LIGHT";
    case PLANT_ADVICE_WATER: return "WATER";
    case PLANT_ADVICE_LIGHT_SATURATED: return "LIGHT_SATURATED";
    case PLANT_ADVICE_LIGHT_OK_SOIL_OK: return "LIGHT_OK_SOIL_OK";
    case PLANT_ADVICE_LIGHT_OK_SOIL_DRYING: return "LIGHT_OK_SOIL_DRYING";
    case PLANT_ADVICE_SOIL_ONLY: return "SOIL_ONLY";
    case PLANT_ADVICE_LIGHT_ONLY: return "LIGHT_ONLY";
    case PLANT_ADVICE_COLLECTING: return "COLLECTING";
    case PLANT_ADVICE_UNCALIBRATED: return "UNCALIBRATED";
    }
    return "UNKNOWN";
}

/* plant_sensor_status_name: see plant_analysis.h. */
const char *plant_sensor_status_name(plant_sensor_status s)
{
    switch (s) {
    case PLANT_SENSOR_NEVER_SEEN: return "NEVER_SEEN";
    case PLANT_SENSOR_OK: return "OK";
    case PLANT_SENSOR_STALE: return "STALE";
    case PLANT_SENSOR_FAILING: return "FAILING";
    }
    return "UNKNOWN";
}

/* plant_light_verdict_name: see plant_analysis.h. */
const char *plant_light_verdict_name(plant_light_verdict v)
{
    switch (v) {
    case PLANT_LIGHT_UNAVAILABLE: return "UNAVAILABLE";
    case PLANT_LIGHT_INSUFFICIENT_DATA: return "INSUFFICIENT_DATA";
    case PLANT_LIGHT_TARGET_UNSET: return "TARGET_UNSET";
    case PLANT_LIGHT_LOWER_BOUND: return "LOWER_BOUND";
    case PLANT_LIGHT_LOW: return "LOW";
    case PLANT_LIGHT_ENOUGH: return "ENOUGH";
    }
    return "UNKNOWN";
}

/* plant_soil_state_name: see plant_analysis.h. */
const char *plant_soil_state_name(plant_soil_state s)
{
    switch (s) {
    case PLANT_SOIL_UNAVAILABLE: return "UNAVAILABLE";
    case PLANT_SOIL_COLLECTING: return "COLLECTING";
    case PLANT_SOIL_NEAR_AIR: return "NEAR_AIR";
    case PLANT_SOIL_DRY: return "DRY";
    case PLANT_SOIL_BELOW_MOIST_REF: return "BELOW_MOIST_REF";
    case PLANT_SOIL_AT_MOIST_REF: return "AT_MOIST_REF";
    }
    return "UNKNOWN";
}

/* plant_soil_trend_name: see plant_analysis.h. */
const char *plant_soil_trend_name(plant_soil_trend t)
{
    switch (t) {
    case PLANT_TREND_UNKNOWN: return "UNKNOWN";
    case PLANT_TREND_STABLE: return "STABLE";
    case PLANT_TREND_DRYING: return "DRYING";
    case PLANT_TREND_RISING: return "RISING";
    }
    return "UNKNOWN";
}

/* plant_moisture_band_name: see plant_analysis.h. */
const char *plant_moisture_band_name(plant_moisture_band b)
{
    switch (b) {
    case PLANT_MOISTURE_NONE: return "NONE";
    case PLANT_MOISTURE_VERY_DRY: return "VERY_DRY";
    case PLANT_MOISTURE_NEEDS_WATER: return "NEEDS_WATER";
    case PLANT_MOISTURE_GETTING_DRY: return "GETTING_DRY";
    case PLANT_MOISTURE_HEALTHY_DAMP: return "HEALTHY_DAMP";
    case PLANT_MOISTURE_MOIST: return "MOIST";
    case PLANT_MOISTURE_VERY_WET: return "VERY_WET";
    }
    return "UNKNOWN";
}

/* plant_light_note: see plant_analysis.h. */
const char *plant_light_note(plant_light_verdict v)
{
    switch (v) {
    case PLANT_LIGHT_UNAVAILABLE:
        return "Light sensor unavailable, so no light advice.";
    case PLANT_LIGHT_INSUFFICIENT_DATA:
        return "Light readings cover under 80% of the last 24 complete "
               "hours, so light is not judged yet.";
    case PLANT_LIGHT_TARGET_UNSET:
        return "Light is measured, but there is no daily light target "
               "until the plant is identified, so it is not judged.";
    case PLANT_LIGHT_LOWER_BOUND:
        return "The light sensor saturated, so the daily total is only a "
               "lower bound and is not judged.";
    case PLANT_LIGHT_LOW:
        return "Daily light is below the target; consider a brighter spot.";
    case PLANT_LIGHT_ENOUGH:
        return "Daily light meets the target.";
    }
    return "Light state unknown.";
}

/* plant_soil_note: see plant_analysis.h. */
const char *plant_soil_note(plant_soil_state s, int dry_threshold_set)
{
    switch (s) {
    case PLANT_SOIL_UNAVAILABLE:
        return "Soil sensor unavailable, so no watering advice.";
    case PLANT_SOIL_COLLECTING:
        return "Soil is collecting readings (3 in 10 min are needed).";
    case PLANT_SOIL_NEAR_AIR:
        return "Soil reads like air: the probe may be out of the soil, or "
               "the soil is very dry. Check the probe.";
    case PLANT_SOIL_DRY:
        return "Soil is at or below the dry threshold; water the plant.";
    case PLANT_SOIL_BELOW_MOIST_REF:
        return dry_threshold_set
               ? "Soil is drier than the moist reference but above the dry "
                 "threshold."
               : "Soil is drier than the moist reference. The dry point is "
                 "not calibrated, so there is no watering advice.";
    case PLANT_SOIL_AT_MOIST_REF:
        return "Soil is at the moist reference, so no water is needed now. "
               "This is not a sign of overwatering.";
    }
    return "Soil state unknown.";
}

/* plant_moisture_note: see plant_analysis.h. */
const char *plant_moisture_note(plant_moisture_band b)
{
    switch (b) {
    case PLANT_MOISTURE_NONE:
        return "";
    case PLANT_MOISTURE_VERY_DRY:
        return "Estimate: very dry (approximate). If the soil was not "
               "left to dry, check the probe.";
    case PLANT_MOISTURE_NEEDS_WATER:
        return "Estimate: needs water (approximate).";
    case PLANT_MOISTURE_GETTING_DRY:
        return "Estimate: getting dry.";
    case PLANT_MOISTURE_HEALTHY_DAMP:
        return "Estimate: healthy and damp.";
    case PLANT_MOISTURE_MOIST:
        return "Estimate: moist, or recently watered.";
    case PLANT_MOISTURE_VERY_WET:
        return "Estimate: very wet; check the soil. A high reading alone is "
               "not a sign of overwatering.";
    }
    return "";
}

/* plant_trend_note: see plant_analysis.h. */
const char *plant_trend_note(plant_soil_trend t)
{
    switch (t) {
    case PLANT_TREND_UNKNOWN:
        return "";
    case PLANT_TREND_STABLE:
        return "Soil moisture is stable over the last hour.";
    case PLANT_TREND_DRYING:
        return "Soil has dried over the last hour by more than noise.";
    case PLANT_TREND_RISING:
        return "Soil moisture rose over the last hour by more than noise.";
    }
    return "";
}
