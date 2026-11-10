/**
 * @file
 * @brief Time base of a measurement.
 *
 * phyphox expects every sample with a time stamp in seconds since the start
 * of the experiment. Time zero is set by the state machine when a measurement
 * starts (run control 0x01).
 *
 * @note The time stamps go out as float32. A float has 24 bits of mantissa,
 * so the resolution gets coarser the longer a measurement runs: about 1 µs
 * after 16 s, 0.5 ms after 2 h, 8 ms after one day. The format is kept for
 * compatibility with the existing phyphox experiments.
 */

#ifndef PHYFOB_APP_TIME_H_
#define PHYFOB_APP_TIME_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Set time zero of the measurement.
 * @param t0_ticks Uptime in ticks (k_uptime_ticks()).
 */
void app_time_set_t0(int64_t t0_ticks);

/** @brief Uptime ticks of time zero. */
int64_t app_time_get_t0(void);

/**
 * @brief Convert an uptime tick count into seconds since the start.
 *
 * Sensors pass the tick count they took in their interrupt handler, so the
 * time stamp says when a sample was taken, not when it was read out.
 *
 * @param ticks Uptime in ticks (k_uptime_ticks()).
 * @return Seconds since time zero; negative for moments before the start.
 */
float app_time_from_ticks(int64_t ticks);

/** @brief Seconds since the start of the measurement, as of now. */
float app_time_since_start(void);

/**
 * @brief Pure conversion behind app_time_from_ticks(), for unit tests.
 * @param ticks        Moment to convert.
 * @param t0_ticks     Time zero.
 * @param ticks_per_s  Tick rate.
 */
float app_time_ticks_to_s(int64_t ticks, int64_t t0_ticks, uint32_t ticks_per_s);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_APP_TIME_H_ */
