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

#include <stdbool.h>
#include <stddef.h>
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

/**
 * @brief Read the wall-clock time out of a phyphox event.
 *
 * phyphox writes 17 bytes to the event characteristic (cddf0004): the event
 * type, the experiment time and the system time, both as int64 milliseconds,
 * big endian. The system time is Unix time (UTC).
 *
 * The value is only accepted if it lies between 2020 and 2100. Should a
 * client send it little endian, that is accepted too: read the wrong way
 * round, a time never lands in that range.
 *
 * @param buf    The bytes written by the client.
 * @param len    Their number.
 * @param utc_ms Receives the Unix time in milliseconds.
 * @return true if the event carries a plausible time.
 */
bool app_time_utc_from_event(const uint8_t *buf, size_t len, int64_t *utc_ms);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_APP_TIME_H_ */
