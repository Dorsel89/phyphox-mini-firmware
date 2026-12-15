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

/** What the ring holds: only one kind at a time, switching erases it. */
#define DATALOG_MODE_ENV    0
#define DATALOG_MODE_MOTION 1

/** State of the motion logger (byte 6 of a read of cddf1011). */
#define DATALOG_MOTION_IDLE      0
/** Start command received, the recording begins after the disconnect. */
#define DATALOG_MOTION_ARMED     1
/** Disconnected, start delay running. */
#define DATALOG_MOTION_WAITING   2
#define DATALOG_MOTION_RECORDING 3

/** How the last motion recording ended (byte 7). */
#define DATALOG_END_NONE     0
#define DATALOG_END_CONNECT  1
#define DATALOG_END_AUTOSTOP 2
#define DATALOG_END_RESET    3
#define DATALOG_END_STOP     4

/** Flags of the newest recording (byte 28). */
#define DATALOG_REC_OVERWRITTEN BIT(0)
#define DATALOG_REC_GAPS        BIT(1)

/** Bytes of a read of cddf1011. */
#define DATALOG_STATE_LEN 37

/** The logger settings in effect (restored from flash after a reset). */
struct datalog_state {
	/* environment logger */
	bool running;
	/** LOG_SENSOR_* bits */
	uint8_t mask;
	uint16_t interval_s;
	bool bthome;
	/* motion logger */
	/** DATALOG_MODE_* */
	uint8_t mode;
	/** DATALOG_MOTION_* */
	uint8_t motion_state;
	/** DATALOG_END_* */
	uint8_t end_reason;
	uint8_t sensors;
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
	uint16_t delay_s;
	/* the newest recording */
	/** Samples stored (what command 0x06 sends). */
	uint32_t samples;
	/** Recordings in the log. */
	uint16_t recordings;
	/** Unix time of its first stored sample, 0 = unknown. */
	uint32_t utc_start;
	uint32_t duration_ms;
	/** DATALOG_REC_* */
	uint8_t flags;
	uint32_t period_ns;
	/** Samples the ring holds with the current sensors. */
	uint32_t capacity;
};

/**
 * @brief Encode the state as a read of cddf1011 returns it.
 *
 * Bytes 0-4 as in v1, 5-32 as in firmware 1.2.0, 33-36 the capacity (new
 * in 2.0.0). Little endian.
 *
 * @param out Destination, DATALOG_STATE_LEN bytes.
 */
void datalog_state_encode(uint8_t *out, const struct datalog_state *st);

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
