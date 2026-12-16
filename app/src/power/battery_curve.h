/**
 * @file
 * @brief Coin cell voltage to state of charge (no hardware access).
 */

#ifndef PHYFOB_BATTERY_CURVE_H_
#define PHYFOB_BATTERY_CURVE_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Estimate the remaining charge of a CR2032 from its voltage.
 *
 * Linear interpolation between the points 3.00 V = 100 %, 2.90 V = 42 %,
 * 2.74 V = 18 %, 2.44 V = 6 % and 2.10 V = 0 %. These are the sections of
 * battery_level_in_percent() in app_util.h of the Nordic nRF5 SDK; the
 * results are identical to that function for every voltage.
 *
 * @note A rough estimate only. The voltage of a coin cell depends strongly
 * on load and temperature: a cell reads lower while the radio is active and
 * in the cold, and recovers afterwards.
 *
 * @param millivolt Cell voltage in mV.
 * @return Remaining charge in percent, 0..100.
 */
uint8_t battery_cr2032_percent(uint16_t millivolt);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_BATTERY_CURVE_H_ */
