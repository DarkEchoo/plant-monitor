#ifndef ANALYSIS_PLANT_ANALYSIS_H
#define ANALYSIS_PLANT_ANALYSIS_H

#include "storage/record.h"

#include <stdint.h>

/*
 * Plant analysis: one set of plant-care advice from the light and soil
 * readings the hub accepts. See "Analysis plan" in docs/design.md; the
 * design is the authority if the two disagree.
 *
 * This module makes no clock, file, socket or heap calls. The hub passes
 * in each accepted record (plant_analysis_add) and the current monotonic
 * time (plant_analysis_evaluate). All times are CLOCK_MONOTONIC
 * nanoseconds from one boot: the hub's time and the capture times in the
 * records share that clock. Everything is integer arithmetic.
 *
 * - Soil smoothing: the median of the last PLANT_SOIL_WINDOW_READINGS
 *   valid soil readings no older than PLANT_SOIL_MAX_AGE_NS, and only
 *   with at least PLANT_SOIL_MIN_READINGS of them. Single soil readings
 *   spread by about +-30 counts (SD) in moist soil, so no decision is
 *   made from one reading.
 * - Soil state: compared with the references that were measured
 *   (docs/reviews/M4-sensor-calibration-results.md): air about 322 raw
 *   counts and moist soil about 850. 850 is the moist reference, not a
 *   sign of overwatering. The dry threshold is PLANT_SOIL_DRY_THRESHOLD_
 *   COUNTS (500), chosen by the team on 2026-12-09 from the air and
 *   freshly watered references and published readings of the same
 *   sensor, not from a measured dry-soil point: a median at or below it
 *   is DRY, which gives watering advice. soil_dry_threshold_measured
 *   stays 0 until dry soil is measured, so the hub keeps listing the
 *   threshold as not calibrated (uncalibrated=...).
 *   NEAR_AIR (air + 30 = 352 or less) is checked first, so a probe out of
 *   the soil gives CHECK_SOIL_PROBE, never a watering instruction.
 * - Moisture estimate (PROVISIONAL): the same median on a straight line
 *   from soil_estimate_dry_ref_counts (0%) to soil_estimate_wet_ref_counts
 *   (100%), rounded and clamped, with a descriptive band from the
 *   PLANT_MOISTURE_*_MIN_COUNTS bounds. The defaults, 300 and 1000, and
 *   the bands were chosen by the team on 2026-12-08 without a dry-soil
 *   measurement; they are not a calibration. On 2026-12-09 the
 *   NEEDS_WATER band was aligned with the dry threshold (400-500). The
 *   estimate is reported only: it sets no soil state and no advice. The
 *   soil state alone decides DRY and WATER, and a high band is never a
 *   sign of overwatering.
 * - Soil trend: a 10-minute history of full 5-reading medians; the
 *   median now (also from 5 readings) against the newest one 1 h to
 *   80 min older. A change counts only when it is at least the noise
 *   bound (soil_trend_min_change_counts), which was worked out for
 *   5-reading medians.
 * - Light exposure: each valid light reading counts for the time since
 *   that sensor's previous reading, capped at PLANT_LIGHT_MAX_CREDIT_NS,
 *   so gaps are never filled in. Totals are kept in one-hour slots of
 *   the monotonic clock. A "24 h" total is the last 24 COMPLETE hours
 *   (the current, partial hour is reported apart), so it changes once an
 *   hour and never drops at an hour boundary. Coverage is the share of
 *   those 24 hours that readings cover. No daily light target is known
 *   until the plant is chosen, so the target starts unset and light is
 *   reported but not judged.
 * - Ranges: a valid soil value above PLANT_SOIL_MAX_VALID_COUNTS or a
 *   valid light value above PLANT_LIGHT_SATURATED_MLX cannot come from
 *   the drivers (the hub's wire checks refuse them); it is counted and
 *   not used. A reading with no monotonic time (0) is counted and not
 *   used.
 * - Sensors: each is NEVER_SEEN, OK, STALE (no valid reading for 3
 *   sampling intervals) or FAILING (the last 3 readings invalid). A
 *   sensor that is not OK gives no advice of its own; the other sensor's
 *   advice still goes out (docs/design.md, failure-mode table).
 * - State starts empty: after a hub restart nothing is replayed.
 */

#define PLANT_NS_PER_S UINT64_C(1000000000)

#define PLANT_SOIL_WINDOW_READINGS 5u
#define PLANT_SOIL_MIN_READINGS 3u
#define PLANT_SOIL_MAX_AGE_NS (UINT64_C(600) * PLANT_NS_PER_S)       /* 10 min */
#define PLANT_SOIL_HISTORY_SLOTS 144u                                /* 24 h */
#define PLANT_SOIL_HISTORY_PERIOD_NS (UINT64_C(600) * PLANT_NS_PER_S)
#define PLANT_SOIL_TREND_MIN_AGE_NS (UINT64_C(3600) * PLANT_NS_PER_S) /* 1 h */
#define PLANT_SOIL_TREND_MAX_AGE_NS (UINT64_C(4800) * PLANT_NS_PER_S) /* 80 min */

#define PLANT_LIGHT_SLOT_NS (UINT64_C(3600) * PLANT_NS_PER_S)        /* 1 h */
#define PLANT_LIGHT_SLOTS 72u                                        /* 3 days */
#define PLANT_LIGHT_PERIOD_SLOTS 24u                                 /* 24 h */
#define PLANT_LIGHT_PERIODS 3u
#define PLANT_LIGHT_PERIOD_MS UINT64_C(86400000)
#define PLANT_LIGHT_MAX_CREDIT_NS (UINT64_C(20) * PLANT_NS_PER_S)
#define PLANT_LIGHT_MIN_COVERAGE_PCT 80u
/* The driver's largest light value (raw count 65535): saturated. Must
 * equal WIRE_LIGHT_MAX_VALID_MLX (checked in src/hub/hub.c). */
#define PLANT_LIGHT_SATURATED_MLX UINT32_C(54612500)
/* The driver's largest valid soil value. Must equal
 * SOIL_CAPACITANCE_MAX_VALID_COUNTS (checked in src/hub/hub.c). */
#define PLANT_SOIL_MAX_VALID_COUNTS UINT32_C(4095)

/* The default dry-soil threshold in raw counts: a soil median at or
 * below it is DRY (watering advice). Chosen by the team on 2026-12-09
 * from the air and freshly watered references, published readings of
 * the same sensor and the moisture estimate's scale; not a measured
 * dry-soil point. */
#define PLANT_SOIL_DRY_THRESHOLD_COUNTS 500u

/* Moisture estimate bands, on the soil median in raw counts (provisional,
 * chosen 2026-12-08, not measured; NEEDS_WATER aligned with the dry
 * threshold on 2026-12-09). Each runs up to the next one's minimum;
 * below NEEDS_WATER is VERY_DRY. They are fixed counts, not derived from
 * the estimate's ends: changing those ends does not move them, so they
 * need their own review once soil is measured. GETTING_DRY starts just
 * above the default dry threshold, so with the default settings
 * NEEDS_WATER (and VERY_DRY above the NEAR_AIR bound) is exactly DRY. */
#define PLANT_MOISTURE_NEEDS_WATER_MIN_COUNTS 400u
#define PLANT_MOISTURE_GETTING_DRY_MIN_COUNTS (PLANT_SOIL_DRY_THRESHOLD_COUNTS + 1u)
#define PLANT_MOISTURE_HEALTHY_DAMP_MIN_COUNTS 750u
#define PLANT_MOISTURE_MOIST_MIN_COUNTS 850u
#define PLANT_MOISTURE_VERY_WET_MIN_COUNTS 950u

#define PLANT_STALE_INTERVALS 3u
#define PLANT_FAILING_STREAK 3u

typedef enum {
    PLANT_ANALYSIS_OK = 0,
    PLANT_ANALYSIS_ARGUMENT,      /* a NULL pointer; nothing changed */
    PLANT_ANALYSIS_BAD_CONFIG,    /* the settings contradict each other */
    PLANT_ANALYSIS_IGNORED        /* the record was not used (counted) */
} plant_analysis_status;

/* Measured references and settings. See plant_analysis_default_config. */
typedef struct {
    uint32_t soil_air_ref_counts;            /* measured: 322 (n = 20) */
    uint32_t soil_moist_ref_counts;          /* measured: about 850 */
    uint32_t soil_near_air_margin_counts;    /* NEAR_AIR: <= air + this */
    uint32_t soil_moist_band_counts;         /* AT_MOIST_REF: >= moist - this */
    uint32_t soil_trend_min_change_counts;   /* a trend beyond noise */
    int soil_dry_threshold_set;              /* default 1 (500 counts) */
    uint32_t soil_dry_threshold_counts;      /* DRY: median <= this */
    int soil_dry_threshold_measured;         /* 0: team choice, not measured */
    uint32_t soil_estimate_dry_ref_counts;   /* estimate 0%: provisional 300 */
    uint32_t soil_estimate_wet_ref_counts;   /* estimate 100%: provisional 1000 */
    int soil_estimate_refs_measured;         /* 0: provisional, not measured */
    int light_target_set;                    /* 0: plant not chosen */
    uint64_t light_target_lux_hours_per_day;
    uint64_t light_interval_ns;              /* capture's light interval */
    uint64_t soil_interval_ns;               /* capture's soil interval */
} plant_analysis_config;

typedef enum {
    PLANT_SENSOR_NEVER_SEEN = 0,
    PLANT_SENSOR_OK,
    PLANT_SENSOR_STALE,
    PLANT_SENSOR_FAILING
} plant_sensor_status;

typedef enum {
    PLANT_LIGHT_UNAVAILABLE = 0,     /* the light sensor is not OK */
    PLANT_LIGHT_INSUFFICIENT_DATA,   /* under 80% of 24 h covered */
    PLANT_LIGHT_TARGET_UNSET,        /* reported, not judged */
    PLANT_LIGHT_LOWER_BOUND,         /* saturated and below target */
    PLANT_LIGHT_LOW,
    PLANT_LIGHT_ENOUGH
} plant_light_verdict;

typedef enum {
    PLANT_SOIL_UNAVAILABLE = 0,      /* the soil sensor is not OK */
    PLANT_SOIL_COLLECTING,           /* under 3 recent valid readings */
    PLANT_SOIL_NEAR_AIR,             /* probe out, or very dry soil */
    PLANT_SOIL_DRY,                  /* at or below the dry threshold */
    PLANT_SOIL_BELOW_MOIST_REF,
    PLANT_SOIL_AT_MOIST_REF
} plant_soil_state;

typedef enum {
    PLANT_TREND_UNKNOWN = 0,         /* no median about 1 h old */
    PLANT_TREND_STABLE,
    PLANT_TREND_DRYING,
    PLANT_TREND_RISING
} plant_soil_trend;

typedef enum {
    PLANT_MOISTURE_NONE = 0,         /* no soil median */
    PLANT_MOISTURE_VERY_DRY,         /* under 400 */
    PLANT_MOISTURE_NEEDS_WATER,      /* 400-500 */
    PLANT_MOISTURE_GETTING_DRY,      /* 501-749 */
    PLANT_MOISTURE_HEALTHY_DAMP,     /* 750-849 */
    PLANT_MOISTURE_MOIST,            /* 850-949: moist or recently watered */
    PLANT_MOISTURE_VERY_WET          /* 950 and up: check the soil */
} plant_moisture_band;

typedef enum {
    PLANT_ADVICE_NO_DATA = 0,
    PLANT_ADVICE_CHECK_SOIL_PROBE,
    PLANT_ADVICE_LOW_LIGHT_SOIL_MOIST,
    PLANT_ADVICE_LOW_LIGHT_SOIL_DRY,
    PLANT_ADVICE_LOW_LIGHT,
    PLANT_ADVICE_WATER,
    PLANT_ADVICE_LIGHT_SATURATED,
    PLANT_ADVICE_LIGHT_OK_SOIL_OK,
    PLANT_ADVICE_LIGHT_OK_SOIL_DRYING,
    PLANT_ADVICE_SOIL_ONLY,
    PLANT_ADVICE_LIGHT_ONLY,
    PLANT_ADVICE_COLLECTING,
    PLANT_ADVICE_UNCALIBRATED
} plant_advice;

/* One sensor's recent readings and counts. */
typedef struct {
    int seen;                    /* any reading, valid or not */
    int have_valid;
    uint64_t last_mono_ns;       /* last reading used (valid or not) */
    uint64_t last_valid_mono_ns;
    uint64_t last_valid_wall_ns;
    int last_valid_clock_untrusted;
    uint32_t invalid_streak;
    uint64_t valid;              /* counts since the analysis started */
    uint64_t invalid;
    uint64_t untimed;            /* no monotonic time: not used */
    uint64_t out_of_order;       /* older than the last one: not used */
    uint64_t out_of_range;       /* valid but beyond the driver: not used */
} plant_sensor_track;

typedef struct {
    uint64_t hour_plus_1;        /* monotonic hour + 1; 0 = empty */
    uint64_t mlx_ms;             /* millilux x milliseconds */
    uint64_t covered_ms;
    uint32_t saturated;
} plant_light_slot;

typedef struct {
    uint64_t mono_ns;
    uint32_t median_counts;
} plant_soil_point;

typedef struct {
    plant_analysis_config cfg;
    plant_sensor_track light;
    plant_sensor_track soil;
    plant_light_slot light_slots[PLANT_LIGHT_SLOTS];
    uint32_t soil_counts[PLANT_SOIL_WINDOW_READINGS];   /* ring */
    uint64_t soil_mono_ns[PLANT_SOIL_WINDOW_READINGS];
    uint32_t soil_used;          /* entries in the ring, up to 5 */
    uint32_t soil_next;          /* next ring slot */
    plant_soil_point history[PLANT_SOIL_HISTORY_SLOTS]; /* ring */
    uint32_t history_used;
    uint32_t history_next;
    uint64_t next_history_ns;
} plant_analysis;

/* One evaluation, at one time. */
typedef struct {
    plant_advice advice;
    plant_sensor_status light_status;
    plant_sensor_status soil_status;
    plant_light_verdict light;
    plant_soil_state soil;
    plant_soil_trend trend;

    uint64_t light_mlx_hours_24h;        /* millilux-hours, last 24
                                            complete hours */
    uint32_t light_coverage_pct_24h;     /* floor of the covered share */
    uint64_t light_mlx_hours_this_hour;  /* the current, partial hour:
                                            reported, not judged */
    uint32_t light_saturated_24h;
    uint32_t light_days_judged;          /* 24 h periods with coverage */
    int light_low_days_known;            /* 0 without a target */
    uint32_t light_low_days;             /* of light_days_judged */

    int soil_have_median;
    uint32_t soil_median_counts;
    uint32_t soil_readings_used;
    int trend_have;
    int64_t soil_trend_counts_per_hour;
    int soil_moisture_have;              /* with a soil median only */
    uint32_t soil_moisture_estimate_pct; /* 0-100, provisional estimate */
    plant_moisture_band soil_moisture_band;

    int light_target_set;                /* copies of the settings */
    int soil_dry_threshold_set;
    int soil_dry_threshold_measured;
    int soil_estimate_refs_measured;
} plant_analysis_result;

/* plant_analysis_default_config: the measured references, the team's
 * dry threshold (500) and the provisional estimate ends; no light target. */
void plant_analysis_default_config(plant_analysis_config *cfg);

/*
 * plant_analysis_init: an empty analysis with cfg (NULL: the defaults).
 * PLANT_ANALYSIS_BAD_CONFIG if the settings contradict each other: the
 * NEAR_AIR bound must be below the moist band, a set dry threshold must
 * lie between them, a measured dry threshold must be set, both
 * intervals must be nonzero, and the estimate's wet end must be above
 * its dry end.
 */
plant_analysis_status plant_analysis_init(plant_analysis *pa,
                                          const plant_analysis_config *cfg);

/*
 * plant_analysis_add: use one accepted light or soil record. A record
 * with no monotonic time, older than that sensor's last one, or valid
 * but out of the driver's range, is counted and not used
 * (PLANT_ANALYSIS_IGNORED), as is any other record type.
 */
plant_analysis_status plant_analysis_add(plant_analysis *pa,
                                         const storage_record *rec);

/*
 * plant_analysis_evaluate: the advice at now_ns. Also saves a full
 * 5-reading soil median in the trend history at most every
 * PLANT_SOIL_HISTORY_PERIOD_NS.
 */
plant_analysis_status plant_analysis_evaluate(plant_analysis *pa,
                                              uint64_t now_ns,
                                              plant_analysis_result *out);

/*
 * plant_analysis_combine: the advice table. The first rule that matches
 * wins:
 *  1. light and soil both UNAVAILABLE       -> NO_DATA
 *  2. soil NEAR_AIR                         -> CHECK_SOIL_PROBE
 *  3. light LOW, soil AT_MOIST_REF          -> LOW_LIGHT_SOIL_MOIST
 *  4. light LOW, soil DRY                   -> LOW_LIGHT_SOIL_DRY
 *  5. light LOW                             -> LOW_LIGHT
 *  6. soil DRY                              -> WATER
 *  7. light LOWER_BOUND                     -> LIGHT_SATURATED
 *  8. light ENOUGH, trend DRYING, soil AT_MOIST_REF or BELOW_MOIST_REF
 *                                           -> LIGHT_OK_SOIL_DRYING
 *  9. light ENOUGH, soil AT_MOIST_REF, or BELOW_MOIST_REF with a dry
 *     threshold set (so it is above it)     -> LIGHT_OK_SOIL_OK
 * 10. light UNAVAILABLE                     -> SOIL_ONLY
 * 11. soil UNAVAILABLE                      -> LIGHT_ONLY
 * 12. light INSUFFICIENT_DATA or soil COLLECTING -> COLLECTING
 * 13. anything else needs a setting that is not set -> UNCALIBRATED
 * DRY needs a dry threshold (set by default; a config may unset it), so
 * with none set only rules without it can match. NEAR_AIR comes before
 * DRY, so a probe out of the soil is never a reason to water, and moist
 * soil is never a reason to water.
 */
plant_advice plant_analysis_combine(plant_light_verdict light,
                                    plant_soil_state soil,
                                    plant_soil_trend trend,
                                    int dry_threshold_set);

/*
 * The names below are stable text for logs. plant_*_note are one
 * sentence each for the advice line; none contains '=' or '"', so the
 * soak tools' key=value reader cannot mistake them for fields.
 */
const char *plant_advice_name(plant_advice a);
const char *plant_sensor_status_name(plant_sensor_status s);
const char *plant_light_verdict_name(plant_light_verdict v);
const char *plant_soil_state_name(plant_soil_state s);
const char *plant_soil_trend_name(plant_soil_trend t);
const char *plant_moisture_band_name(plant_moisture_band b);
const char *plant_light_note(plant_light_verdict v);
const char *plant_soil_note(plant_soil_state s, int dry_threshold_set);
const char *plant_trend_note(plant_soil_trend t);
const char *plant_moisture_note(plant_moisture_band b);

#endif
