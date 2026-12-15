/**
 * @file
 * @brief Event bus of the firmware: zbus channels and their message types.
 *
 * The modules never call each other to pass on what happened. They publish
 * a message on a channel, and every module that cares observes that channel.
 *
 * | channel         | published by       | observed by                        |
 * |-----------------|--------------------|------------------------------------|
 * | conn_state_chan | ble (connection)   | app, sensors, datalog, power,      |
 * |                 |                    | ble (params)                       |
 * | run_req_chan    | ble (GATT write)   | app                                |
 * | run_ctrl_chan   | app                | sensors, datalog                   |
 * | app_state_chan  | app                | ble (advertising), fota            |
 * | sensor_cfg_chan | ble (GATT write)   | sensors, ble (params)              |
 * | sensor_data_chan| sensors            | ble (GATT notify)                  |
 * | datalog_cmd_chan| ble (GATT write)   | datalog                            |
 * | bthome_chan     | datalog            | ble (advertising payload), app     |
 * | battery_chan    | power (battery)    | ble (battery service)              |
 * | time_sync_chan  | ble (GATT write)   | datalog                            |
 * | motion_ctrl_chan| datalog            | sensors (lsm6dsr)                  |
 *
 * All observers are zbus *listeners*: their callback runs right inside
 * zbus_chan_pub(), in the thread of the publisher. A callback therefore only
 * copies what it needs and hands the real work to its own work item.
 *
 * One stream does not go over zbus: the samples of a motion recording
 * (several KB/s, see motion_q). zbus would copy every message into the
 * channel, and a listener would run in the producer's thread, which is not
 * the thread that owns the flash.
 */

#ifndef PHYFOB_EVENTS_H_
#define PHYFOB_EVENTS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/zbus/zbus.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largest configuration a sensor config characteristic can hold. */
#define PHYFOB_CFG_MAX_LEN 20

/** How long a publisher waits for a busy channel before giving up. */
#define PHYFOB_PUB_TIMEOUT K_MSEC(100)

/** Sensors with a configuration characteristic. */
enum sensor_id {
	SENSOR_ID_BMP581,
	SENSOR_ID_LSM6DSR,
	SENSOR_ID_HDC1080,
	SENSOR_ID_STCC4,
	SENSOR_ID_COUNT,
};

/** Data streams, one per notify characteristic. */
enum data_stream {
	STREAM_BMP581,
	STREAM_LSM6DSR_ACC,
	STREAM_LSM6DSR_GYR,
	STREAM_HDC1080,
	STREAM_STCC4,
	STREAM_DATALOG,
	STREAM_COUNT,
};

/** Link state, published on every change of the connection. */
struct conn_state_msg {
	bool connected;
	/** Connection interval in units of 1.25 ms (0 while disconnected). */
	uint16_t interval;
	uint16_t latency;
	/** Supervision timeout in units of 10 ms. */
	uint16_t timeout;
	/** ATT MTU; a notification carries at most mtu - 3 bytes. */
	uint16_t mtu;
};

/** Values phyphox writes to the run control characteristic (cddf0004). */
enum run_cmd {
	RUN_CMD_PAUSE = 0x00,
	RUN_CMD_START = 0x01,
	RUN_CMD_CLEAR = 0x02,
	RUN_CMD_SYNC = 0xFF,
};

/** A run control command as received, not yet checked against the state. */
struct run_req_msg {
	uint8_t cmd;
};

/** What the state machine decided: a measurement started or stopped. */
struct run_ctrl_msg {
	bool running;
	/** Uptime ticks at the start; time zero of all sensor timestamps. */
	int64_t t0_ticks;
};

/** States of the device, see src/app/app_sm.c. */
enum app_state {
	APP_STATE_BOOT,
	APP_STATE_ADV_IDLE,
	APP_STATE_ADV_FAST,
	APP_STATE_ADV_BTHOME,
	APP_STATE_CONNECTED,
	APP_STATE_MEASURING,
};

struct app_state_msg {
	enum app_state state;
};

/** A configuration written by the client; already validated. */
struct sensor_cfg_msg {
	enum sensor_id id;
	uint8_t len;
	uint8_t raw[PHYFOB_CFG_MAX_LEN];
};

/**
 * One finished notification payload.
 *
 * Only a reference is passed on, nothing is copied on the bus: the buffer
 * belongs to the sensor module and is valid until zbus_chan_pub() returns.
 * This is safe because all observers are listeners (see file comment).
 */
struct sensor_data_msg {
	enum data_stream stream;
	const uint8_t *buf;
	uint16_t len;
};

/** Bits of the datalog sensor mask, also used for BTHome. */
#define LOG_SENSOR_CO2         BIT(0)
#define LOG_SENSOR_TEMPERATURE BIT(1)
#define LOG_SENSOR_HUMIDITY    BIT(2)
#define LOG_SENSOR_PRESSURE    BIT(3)
#define LOG_SENSOR_ALL         0x0F

/** Commands of the datalog control characteristic (cddf1011), byte 0. */
enum datalog_cmd {
	DATALOG_CMD_STOP = 0x00,
	DATALOG_CMD_START = 0x01,
	DATALOG_CMD_DUMP = 0x02,
	DATALOG_CMD_ERASE = 0x03,
	DATALOG_CMD_BTHOME = 0x04,
	/** Arm a motion recording (7 bytes, since 1.2.0 / 2.0.0). */
	DATALOG_CMD_MOTION_START = 0x05,
	/** Read a motion recording out. */
	DATALOG_CMD_MOTION_DUMP = 0x06,
	DATALOG_CMD_TEST_FILL = 0x7E,
};

/** Longest command frame on cddf1011 (motion start). */
#define DATALOG_CMD_MAX_LEN 7

/** A datalog command as written by the client. */
struct datalog_cmd_msg {
	uint8_t cmd;
	/** start: LOG_SENSOR_* bits; motion start: MOTION_SENSOR_* bits. */
	uint8_t mask;
	/**
	 * start: interval [s]; dump: maximum age [min]; BTHome: on/off;
	 * motion start: start delay [s]; motion dump: recording (0 = newest).
	 */
	uint16_t param;
	/** Motion start only: rate code 1..5 and the two range codes. */
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
};

/**
 * Hands the LSM6DSR to the motion logger and back.
 *
 * start: the sensor leaves whatever it did and puts its samples into
 * motion_q. stop: the FIFO is read to the end, the last block carries
 * MOTION_BLOCK_END, the sensor is switched off.
 */
struct motion_ctrl_msg {
	bool start;
	/** Copied into every block, so blocks of an earlier recording can be told apart. */
	uint8_t gen;
	/** Bit 0 acceleration, bit 1 angular rate (as byte 0 of cddf1002). */
	uint8_t sensors;
	/** Rate code 1..5 (12.5 .. 208 Hz). */
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
};

/** The period in the block was measured (otherwise nominal, corrected by freq_fine). */
#define MOTION_BLOCK_MEASURED BIT(0)
/** Samples were lost right before this block (FIFO overrun). */
#define MOTION_BLOCK_GAP      BIT(1)
/** The last block of the recording (may hold no samples). */
#define MOTION_BLOCK_END      BIT(2)

#if defined(CONFIG_PHYFOB_MOTIONLOG)
/**
 * Raw samples of a motion recording, from the LSM6DSR module (sensor work
 * queue) to the datalogger (datalog work queue) through motion_q.
 */
struct motion_block {
	/** Uptime [ns] at which sample "first" was taken. */
	int64_t t_first_ns;
	/** Number of the first sample, counted from the start of the FIFO. */
	uint32_t first;
	/** Sample period [ns]. */
	uint32_t period_ns;
	uint8_t gen;
	/** MOTION_BLOCK_* */
	uint8_t flags;
	/** Samples in data. */
	uint8_t n;
	/** INTERNAL_FREQ_FINE of the chip. */
	int8_t freq_fine;
	/** x, y, z int16 little endian per sensor, acceleration first. */
	uint8_t data[CONFIG_PHYFOB_MOTIONLOG_BLOCK_SIZE];
};

extern struct k_msgq motion_q;
#endif

/** Values to broadcast as BTHome advertisement; mask 0 ends a burst. */
struct bthome_msg {
	uint8_t mask;
	float co2_ppm;
	float temperature_c;
	float humidity_rh;
	float pressure_hpa;
};

struct battery_msg {
	uint8_t percent;
	uint16_t millivolt;
};

/** The wall-clock time a client sent along (phyphox does with every event). */
struct time_sync_msg {
	/** Unix time (UTC) in milliseconds. */
	int64_t utc_ms;
	/** Uptime ticks at the moment the time arrived. */
	int64_t uptime_ticks;
};

ZBUS_CHAN_DECLARE(conn_state_chan, run_req_chan, run_ctrl_chan, app_state_chan,
		  sensor_cfg_chan, sensor_data_chan, datalog_cmd_chan, bthome_chan,
		  battery_chan, time_sync_chan, motion_ctrl_chan);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_EVENTS_H_ */
