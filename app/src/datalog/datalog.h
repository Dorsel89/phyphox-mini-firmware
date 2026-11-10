/**
 * @file
 * @brief Standalone data logger (records sensor values while no phone is connected).
 *
 * Commands arrive on datalog_cmd_chan. The functions here only answer
 * questions the GATT layer has to answer synchronously.
 */

#ifndef PHYFOB_DATALOG_H_
#define PHYFOB_DATALOG_H_

#include <stdbool.h>
#include <stdint.h>

#include "events/events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The logger settings in effect (restored from flash after a reset). */
struct datalog_state {
	bool running;
	/** LOG_SENSOR_* bits */
	uint8_t mask;
	uint16_t interval_s;
	bool bthome;
};

/** @brief Copy the current settings, e.g. for a read of cddf1011. */
void datalog_get_state(struct datalog_state *state);

/**
 * @brief Check a command before it is published on datalog_cmd_chan.
 * @return 0 if the command is known and its parameters are in range,
 *         otherwise -EINVAL.
 */
int datalog_validate_cmd(const struct datalog_cmd_msg *cmd);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_DATALOG_H_ */
