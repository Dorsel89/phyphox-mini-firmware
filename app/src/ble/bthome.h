/**
 * @file
 * @brief BTHome v2 service data (https://bthome.io/format/).
 *
 * BTHome lets receivers that never connect (Home Assistant and others) read
 * sensor values straight from the advertising packets.
 */

#ifndef PHYFOB_BTHOME_H_
#define PHYFOB_BTHOME_H_

#include <stddef.h>
#include <stdint.h>

#include "events/events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** UUID (2) + device info (1) + packet id (2) + temperature (3) +
 *  humidity (3) + pressure (4) + CO2 (3) */
#define BTHOME_MAX_LEN 18

/**
 * @brief Build the service data of a BTHome v2 advertisement.
 *
 * Only the values selected in msg->mask are included, so a receiver never
 * sees made-up zeros for a sensor that was not measured.
 *
 * @param buf       Destination, at least BTHOME_MAX_LEN bytes.
 * @param packet_id Counter; all repetitions of one measurement carry the
 *                  same id, so a receiver can tell them from a new one.
 * @param msg       Values and mask.
 * @return Number of bytes written; 0 if the mask selects no value.
 */
size_t bthome_build(uint8_t *buf, uint8_t packet_id, const struct bthome_msg *msg);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_BTHOME_H_ */
