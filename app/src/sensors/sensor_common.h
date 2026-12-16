/**
 * @file
 * @brief Common interface of all sensor modules.
 *
 * Every sensor module (bmp581/, lsm6dsr/, hdc1080/, stcc4/) fills in a
 * struct phyfob_sensor_ops and registers itself with PHYFOB_SENSOR_DEFINE().
 * The registrations end up in an iterable section, so the common code, the
 * GATT layer and the datalogger find all sensors without knowing them.
 *
 * What the common code (sensor_common.c) does for a module:
 *  - it owns the sensor work queue; all ops except validate() are called
 *    from that one thread, so a module needs no locking of its own and bus
 *    accesses of different sensors never interleave,
 *  - it listens to sensor_cfg_chan and calls apply_config(),
 *  - it switches every sensor off when the connection drops,
 *  - it gates notifications: phyfob_sensor_publish() drops data while no
 *    measurement is running.
 */

#ifndef PHYFOB_SENSOR_COMMON_H_
#define PHYFOB_SENSOR_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/iterable_sections.h>

#include "events/events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One reading for the datalogger. NAN marks a value that is not available. */
struct phyfob_sample {
	float co2_ppm;
	float temperature_c;
	float humidity_rh;
	float pressure_hpa;
};

struct phyfob_sensor_ops {
	/**
	 * @brief Bring the hardware into its low power idle state.
	 * @return 0 or a negative errno; the sensor is then marked as absent.
	 */
	int (*init)(void);

	/**
	 * @brief Check a configuration without touching the hardware.
	 *
	 * Called from the Bluetooth thread before a write is accepted. A
	 * negative return value rejects the write with an ATT error.
	 *
	 * @param cfg Complete configuration (bytes not written keep their
	 *            previous value).
	 * @param len Number of valid bytes in @p cfg.
	 */
	int (*validate)(const uint8_t *cfg, size_t len);

	/**
	 * @brief Apply a validated configuration and start or stop measuring.
	 *
	 * Byte 0 is "enable" for every sensor.
	 */
	int (*apply_config)(const uint8_t *cfg, size_t len);

	/** @brief Stop measuring and return to the low power idle state. */
	int (*stop)(void);

	/**
	 * @brief A measurement was started: discard half-filled packets.
	 *
	 * Optional. Called when run control starts, so the first packet only
	 * holds samples taken after time zero.
	 */
	void (*run_started)(void);

	/**
	 * @brief Take one reading for the datalogger (blocking).
	 *
	 * Optional. Only called while the sensor is not streaming. The module
	 * fills in the fields it measures and leaves the others alone.
	 */
	int (*read_once)(struct phyfob_sample *out);

	/**
	 * @brief Longest connection interval this configuration works with.
	 *
	 * Optional, used to pick the connection parameters automatically.
	 *
	 * @return Interval in milliseconds, 0 if the sensor is off.
	 */
	uint16_t (*max_conn_interval_ms)(const uint8_t *cfg, size_t len);
};

/** Run time state of a sensor, owned by sensor_common.c. */
struct phyfob_sensor_state {
	/** Latest accepted configuration (what a GATT read returns). */
	uint8_t cfg[PHYFOB_CFG_MAX_LEN];
	uint8_t cfg_len;
	bool ready;
	bool cfg_pending;
};

struct phyfob_sensor {
	const char *name;
	enum sensor_id id;
	/** LOG_SENSOR_* bits this sensor can deliver through read_once(). */
	uint8_t log_mask;
	const struct phyfob_sensor_ops *ops;
	struct phyfob_sensor_state *state;
};

/**
 * @brief Register a sensor module.
 *
 * @param _name    C identifier, e.g. bmp581.
 * @param _id      enum sensor_id.
 * @param _mask    LOG_SENSOR_* bits the sensor delivers to the datalogger.
 * @param _ops     Pointer to the module's struct phyfob_sensor_ops.
 * @param ...      Default configuration bytes (what a read returns before
 *                 the first write).
 */
#define PHYFOB_SENSOR_DEFINE(_name, _id, _mask, _ops, ...)                            \
	static struct phyfob_sensor_state _name##_state = {                            \
		.cfg = {__VA_ARGS__},                                                  \
		.cfg_len = NUM_VA_ARGS(__VA_ARGS__),                                   \
	};                                                                             \
	const STRUCT_SECTION_ITERABLE(phyfob_sensor, _name##_sensor) = {               \
		.name = STRINGIFY(_name),                                              \
		.id = _id,                                                             \
		.log_mask = _mask,                                                     \
		.ops = _ops,                                                           \
		.state = &_name##_state,                                               \
	}

/** @brief Look a sensor up by its id; NULL if it is not built in. */
const struct phyfob_sensor *phyfob_sensor_get(enum sensor_id id);

/**
 * @brief Merge a (partial) write into the current configuration and check it.
 *
 * Used by the GATT write handler. Bytes outside [offset, offset + len) keep
 * their current value, exactly as in firmware v1.
 *
 * @param sensor Sensor the write is for.
 * @param data   Bytes written by the client.
 * @param len    Number of bytes written.
 * @param offset Offset of the write.
 * @param out    Receives the merged configuration, ready to be published.
 * @retval 0        The configuration is valid.
 * @retval -EFBIG   offset + len exceeds PHYFOB_CFG_MAX_LEN.
 * @retval -EINVAL  A value is out of range.
 */
int phyfob_sensor_merge_config(const struct phyfob_sensor *sensor, const uint8_t *data,
			       size_t len, size_t offset, struct sensor_cfg_msg *out);

/**
 * @brief Copy the current configuration of a sensor.
 * @return Number of bytes copied.
 */
size_t phyfob_sensor_get_config(const struct phyfob_sensor *sensor, uint8_t *buf, size_t size);

/**
 * @brief Send a finished packet to the client.
 *
 * Does nothing while no measurement is running.
 *
 * @param stream Data characteristic the packet belongs to.
 * @param buf    Payload; only has to stay valid during the call.
 * @param len    Payload length in bytes.
 */
void phyfob_sensor_publish(enum data_stream stream, const uint8_t *buf, uint16_t len);

/** @brief true while a measurement is running (run control started). */
bool phyfob_sensor_running(void);

/**
 * @brief Result of the sensor initialisation at boot.
 * @retval -EAGAIN Still running.
 * @retval 0       Every sensor answered.
 * @retval -EIO    At least one sensor did not answer.
 */
int phyfob_sensor_init_status(void);

/** @brief The work queue all sensor modules do their bus accesses on. */
struct k_work_q *phyfob_sensor_workq(void);

/**
 * @brief Take one reading of every sensor selected in @p mask (blocking).
 *
 * Must not be called from the sensor work queue itself.
 *
 * @param mask LOG_SENSOR_* bits.
 * @param out  Receives the values; fields that were not measured are NAN.
 * @return 0, or -EBUSY if the readout did not finish in time.
 */
int phyfob_sensor_read_all(uint8_t mask, struct phyfob_sample *out);

/** @brief Append a float32 in little endian byte order; returns the next position. */
static inline uint8_t *phyfob_put_float(uint8_t *dst, float value)
{
	uint32_t raw;

	BUILD_ASSERT(sizeof(raw) == sizeof(value));
	memcpy(&raw, &value, sizeof(raw));
	sys_put_le32(raw, dst);
	return dst + sizeof(raw);
}

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_SENSOR_COMMON_H_ */
