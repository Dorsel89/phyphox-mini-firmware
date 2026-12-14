#ifndef _DATALOG_H
#define _DATALOG_H

#include <zephyr/kernel.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Commands on the datalog config characteristic (cddf1011), byte 0.
 * 0x00-0x04 are unchanged since 1.1.0. */
#define DATALOG_CMD_STOP         0x00
#define DATALOG_CMD_START        0x01
#define DATALOG_CMD_DUMP         0x02
#define DATALOG_CMD_ERASE        0x03
#define DATALOG_CMD_BTHOME       0x04
/* since 1.2.0: motion logging (LSM6DSR) */
#define DATALOG_CMD_MOTION_START 0x05
#define DATALOG_CMD_MOTION_DUMP  0x06
#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
#define DATALOG_CMD_TEST_FILL    0x7E
#endif

#define DATALOG_SENSOR_CO2      0x01
#define DATALOG_SENSOR_TEMP     0x02
#define DATALOG_SENSOR_HUMIDITY 0x04
#define DATALOG_SENSOR_PRESSURE 0x08

/* What the ring holds: only one mode at a time, switching erases it. */
#define DATALOG_MODE_ENV    0
#define DATALOG_MODE_MOTION 1

/* State of the motion logger */
#define DATALOG_MOTION_IDLE      0
/* start command received, recording begins after the disconnect */
#define DATALOG_MOTION_ARMED     1
/* disconnected, start delay running */
#define DATALOG_MOTION_WAITING   2
#define DATALOG_MOTION_RECORDING 3

/* How the last motion recording ended */
#define DATALOG_END_NONE     0
#define DATALOG_END_CONNECT  1
#define DATALOG_END_AUTOSTOP 2
#define DATALOG_END_RESET    3
#define DATALOG_END_STOP     4

/* Restores the settings persisted in flash and resumes environment logging
 * if it was active, so a battery change does not lose the configuration.
 * The ring itself is scanned in the background. Returns false if nothing
 * was stored yet (or the flash area is unusable), in which case the caller
 * decides on a default. */
bool init_datalog(void);

/* Legacy form of a command, as used by main(): cmd, sensor mask and the
 * 16-bit parameter (interval in s / max. age in min / BTHome on-off). */
void datalog_configure(uint8_t cmd, uint8_t sensors_mask, uint16_t interval_s);

/* A write to the datalog config characteristic: buf holds the whole value
 * (byte 0 = command). Any thread; the work is done on the datalog queue. */
void datalog_command(const uint8_t *buf, size_t len);

/* Connection opened / closed (BT RX thread). */
void datalog_conn_changed(bool connected);

/* A phyphox event (run control, cddf0004). From the 17-byte form (type,
 * experiment time, system time) the wall-clock time is taken to date the
 * log. Shorter events are ignored. */
void datalog_event_received(const uint8_t *buf, size_t len);

/* FIFO watermark of the LSM6DSR in datalog mode (ISR). */
void datalog_lsm_irq(int64_t uptime_ticks);

struct datalog_state {
	/* environment logger */
	bool running;
	uint8_t mask;
	uint16_t interval_s;
	bool bthome;
	/* motion logger */
	uint8_t mode;
	uint8_t motion_state;
	uint8_t end_reason;
	uint8_t sensors;
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
	uint16_t delay_s;
	/* newest recording */
	uint32_t samples;
	uint16_t recordings;
	/* Unix time of its first sample still stored, 0 = unknown */
	uint32_t utc_start;
	uint32_t duration_ms;
	/* bit 0: its beginning is overwritten, bit 1: it has gaps */
	uint8_t flags;
	uint32_t period_ns;
};

/* Lets the app find out what the fob is actually logging, e.g. to show the
 * configuration that survived a battery change instead of a blank form. */
void datalog_get_state(struct datalog_state *state);

#endif
