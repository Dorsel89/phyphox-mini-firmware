/*
 * Copyright (c) 2025 phyphox:tools
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Public API of the Sensirion STCC4 CO2 sensor driver
 *
 * The sensor is controlled through the generic sensor API plus the custom attributes defined
 * here. Typical use:
 *
 * - Single shot: call sensor_sample_fetch() while the driver is in @ref STCC4_MODE_SLEEP or
 *   @ref STCC4_MODE_IDLE. The call blocks for about 0.5 s (execution time of the single shot
 *   measurement) plus the wake-up time if the sensor was asleep. Do not call it from the idle
 *   path or an ISR.
 * - Continuous: set @ref STCC4_ATTR_MODE to @ref STCC4_MODE_CONTINUOUS and call
 *   sensor_sample_fetch() at most once per second. It returns -ENODATA if no new result is
 *   available yet.
 *
 * Channels: SENSOR_CHAN_CO2 (ppm), SENSOR_CHAN_AMBIENT_TEMP (degC), SENSOR_CHAN_HUMIDITY (%).
 *
 * Mode transitions that stop the continuous measurement block for 1.2 s.
 */

#ifndef INCLUDE_DRIVERS_SENSOR_STCC4_H_
#define INCLUDE_DRIVERS_SENSOR_STCC4_H_

#include <zephyr/drivers/sensor.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Operating mode of the STCC4 */
enum stcc4_mode {
	/** Lowest power; the sensor only answers the wake-up command */
	STCC4_MODE_SLEEP,
	/** Awake, not measuring */
	STCC4_MODE_IDLE,
	/** One result per second */
	STCC4_MODE_CONTINUOUS,
};

/** @brief Custom sensor attributes of the STCC4 driver */
enum stcc4_attribute {
	/** set/get, val1 = enum stcc4_mode */
	STCC4_ATTR_MODE = SENSOR_ATTR_PRIV_START,
	/**
	 * set, val1 = temperature in 0.01 degC, val2 = relative humidity in 0.01 %.
	 * Works in idle and continuous mode; a sleeping sensor is woken up and put back to sleep.
	 */
	STCC4_ATTR_RHT_COMPENSATION,
	/**
	 * set: val1 = reference CO2 concentration in ppm, runs a forced recalibration. Only
	 * allowed outside continuous mode (-EBUSY otherwise); the sensor is left in idle mode.
	 * Blocks for about 90 ms. Returns -EIO if the sensor reports a failed recalibration.
	 * get: val1 = correction applied by the last forced recalibration in ppm.
	 */
	STCC4_ATTR_FORCED_RECALIBRATION,
};

#ifdef __cplusplus
}
#endif

#endif /* INCLUDE_DRIVERS_SENSOR_STCC4_H_ */
