/*
 * Copyright (c) 2025 phyphox:tools
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT sensirion_stcc4

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <drivers/sensor/stcc4.h>

LOG_MODULE_REGISTER(stcc4, CONFIG_SENSOR_LOG_LEVEL);

/* Commands (16 bit, big endian on the wire) */
#define STCC4_CMD_START_CONTINUOUS	0x218B
#define STCC4_CMD_READ_MEASUREMENT	0xEC05
#define STCC4_CMD_STOP_CONTINUOUS	0x3F86
#define STCC4_CMD_MEASURE_SINGLE_SHOT	0x219D
#define STCC4_CMD_FORCED_RECALIBRATION	0x362F
#define STCC4_CMD_GET_PRODUCT_ID	0x365B
#define STCC4_CMD_SET_RHT_COMPENSATION	0xE000
#define STCC4_CMD_ENTER_SLEEP		0x3650

/* Execution times in ms */
#define STCC4_DELAY_WAKE_UP_MS		5
#define STCC4_DELAY_SLEEP_MS		2
#define STCC4_DELAY_STOP_MS		1200
#define STCC4_DELAY_SINGLE_SHOT_MS	500
#define STCC4_DELAY_FRC_MS		90
#define STCC4_DELAY_READ_MS		1
#define STCC4_DELAY_RHT_MS		1

/* Frame layout: every 16 bit word is followed by a CRC-8 byte */
#define STCC4_CRC_POLY			0x31
#define STCC4_CRC_INIT			0xFF
#define STCC4_WORD_SIZE			3
#define STCC4_MEAS_WORDS		4	/* CO2, temperature, humidity, status */
#define STCC4_ID_WORDS			6	/* 32 bit product id, 64 bit serial number */
#define STCC4_MAX_WORDS			STCC4_ID_WORDS
#define STCC4_MAX_TX_SIZE		(2 + 2 * STCC4_WORD_SIZE)

#define STCC4_FRC_FAILED		0xFFFF
#define STCC4_FRC_OFFSET		32768

struct stcc4_config {
	struct i2c_dt_spec bus;
};

struct stcc4_data {
	enum stcc4_mode mode;
	int16_t co2_ppm;
	uint16_t temp_raw;
	uint16_t rh_raw;
	int16_t frc_correction;
};

/** @brief Compute the Sensirion CRC-8 of one data word. */
static uint8_t stcc4_crc(const uint8_t *word)
{
	return crc8(word, 2, STCC4_CRC_POLY, STCC4_CRC_INIT, false);
}

/** @brief Send a command followed by @p num_words data words (each with CRC). */
static int stcc4_write_cmd(const struct device *dev, uint16_t cmd, const uint16_t *words,
			   size_t num_words)
{
	const struct stcc4_config *cfg = dev->config;
	uint8_t buf[STCC4_MAX_TX_SIZE];
	size_t len = 2;

	sys_put_be16(cmd, buf);
	for (size_t i = 0; i < num_words; i++) {
		sys_put_be16(words[i], &buf[len]);
		buf[len + 2] = stcc4_crc(&buf[len]);
		len += STCC4_WORD_SIZE;
	}

	return i2c_write_dt(&cfg->bus, buf, len);
}

/** @brief Read @p num_words words, verify their CRCs and store them host-endian in @p words. */
static int stcc4_read_words(const struct device *dev, uint16_t *words, size_t num_words)
{
	const struct stcc4_config *cfg = dev->config;
	uint8_t buf[STCC4_MAX_WORDS * STCC4_WORD_SIZE];
	int ret;

	ret = i2c_read_dt(&cfg->bus, buf, num_words * STCC4_WORD_SIZE);
	if (ret < 0) {
		return ret;
	}

	for (size_t i = 0; i < num_words; i++) {
		const uint8_t *w = &buf[i * STCC4_WORD_SIZE];

		if (stcc4_crc(w) != w[2]) {
			LOG_ERR("CRC mismatch in word %zu", i);
			return -EIO;
		}
		words[i] = sys_get_be16(w);
	}

	return 0;
}

/** @brief Wake the sensor: a single 0x00 byte; the sensor may NACK it, which is fine. */
static void stcc4_wake_up(const struct device *dev)
{
	const struct stcc4_config *cfg = dev->config;
	const uint8_t byte = 0x00;

	(void)i2c_write_dt(&cfg->bus, &byte, sizeof(byte));
	k_msleep(STCC4_DELAY_WAKE_UP_MS);
}

/** @brief Put the (idle) sensor to sleep. */
static int stcc4_enter_sleep(const struct device *dev)
{
	int ret = stcc4_write_cmd(dev, STCC4_CMD_ENTER_SLEEP, NULL, 0);

	if (ret == 0) {
		k_msleep(STCC4_DELAY_SLEEP_MS);
	}
	return ret;
}

/** @brief Stop continuous measurement; the sensor ends up idle. */
static int stcc4_stop_continuous(const struct device *dev)
{
	int ret = stcc4_write_cmd(dev, STCC4_CMD_STOP_CONTINUOUS, NULL, 0);

	if (ret == 0) {
		k_msleep(STCC4_DELAY_STOP_MS);
	}
	return ret;
}

/** @brief Read the latest measurement into the data struct. */
static int stcc4_read_measurement(const struct device *dev)
{
	struct stcc4_data *data = dev->data;
	uint16_t words[STCC4_MEAS_WORDS];
	int ret;

	ret = stcc4_write_cmd(dev, STCC4_CMD_READ_MEASUREMENT, NULL, 0);
	if (ret < 0) {
		return ret;
	}
	k_msleep(STCC4_DELAY_READ_MS);

	ret = stcc4_read_words(dev, words, ARRAY_SIZE(words));
	if (ret < 0) {
		return ret;
	}

	data->co2_ppm = (int16_t)words[0];
	data->temp_raw = words[1];
	data->rh_raw = words[2];
	/* words[3] is the sensor status, not used */

	return 0;
}

/** @brief Move one step along SLEEP <-> IDLE <-> CONTINUOUS. */
static int stcc4_step_mode(const struct device *dev, enum stcc4_mode next)
{
	struct stcc4_data *data = dev->data;
	int ret = 0;

	switch (next) {
	case STCC4_MODE_SLEEP:
		ret = stcc4_enter_sleep(dev);
		break;
	case STCC4_MODE_IDLE:
		if (data->mode == STCC4_MODE_SLEEP) {
			stcc4_wake_up(dev);
		} else {
			ret = stcc4_stop_continuous(dev);
		}
		break;
	case STCC4_MODE_CONTINUOUS:
		ret = stcc4_write_cmd(dev, STCC4_CMD_START_CONTINUOUS, NULL, 0);
		break;
	}

	if (ret == 0) {
		data->mode = next;
	}
	return ret;
}

/** @brief Switch to @p target, going through idle mode if needed. */
static int stcc4_set_mode(const struct device *dev, enum stcc4_mode target)
{
	struct stcc4_data *data = dev->data;
	int ret;

	while (data->mode != target) {
		enum stcc4_mode next = target;

		if (data->mode != STCC4_MODE_IDLE && target != STCC4_MODE_IDLE) {
			next = STCC4_MODE_IDLE;
		}
		ret = stcc4_step_mode(dev, next);
		if (ret < 0) {
			return ret;
		}
	}

	return 0;
}

/** @brief Single shot measurement, waking and re-sleeping the sensor if needed. */
static int stcc4_single_shot(const struct device *dev)
{
	struct stcc4_data *data = dev->data;
	bool was_asleep = (data->mode == STCC4_MODE_SLEEP);
	int ret;

	if (was_asleep) {
		ret = stcc4_set_mode(dev, STCC4_MODE_IDLE);
		if (ret < 0) {
			return ret;
		}
	}

	ret = stcc4_write_cmd(dev, STCC4_CMD_MEASURE_SINGLE_SHOT, NULL, 0);
	if (ret == 0) {
		k_msleep(STCC4_DELAY_SINGLE_SHOT_MS);
		ret = stcc4_read_measurement(dev);
	}

	if (was_asleep) {
		int sleep_ret = stcc4_set_mode(dev, STCC4_MODE_SLEEP);

		if (ret == 0) {
			ret = sleep_ret;
		}
	}

	return ret;
}

/**
 * @brief Fetch a new sample.
 *
 * Continuous mode: read the latest result, -ENODATA if none is available.
 * Idle or sleep mode: blocking single shot measurement (about 0.5 s).
 */
static int stcc4_sample_fetch(const struct device *dev, enum sensor_channel chan)
{
	struct stcc4_data *data = dev->data;
	int ret;

	if (chan != SENSOR_CHAN_ALL && chan != SENSOR_CHAN_CO2 &&
	    chan != SENSOR_CHAN_AMBIENT_TEMP && chan != SENSOR_CHAN_HUMIDITY) {
		return -ENOTSUP;
	}

	if (data->mode != STCC4_MODE_CONTINUOUS) {
		return stcc4_single_shot(dev);
	}

	ret = stcc4_read_measurement(dev);
	if (ret == -EIO) {
		return ret;
	}
	return (ret < 0) ? -ENODATA : 0;
}

/** @brief Convert micro units (may be negative) to a sensor_value. */
static void stcc4_micro_to_val(int64_t micro, struct sensor_value *val)
{
	val->val1 = (int32_t)(micro / 1000000);
	val->val2 = (int32_t)(micro % 1000000);
}

/** @brief Get CO2 (ppm), temperature (degC) or humidity (%) of the last sample. */
static int stcc4_channel_get(const struct device *dev, enum sensor_channel chan,
			     struct sensor_value *val)
{
	const struct stcc4_data *data = dev->data;

	switch (chan) {
	case SENSOR_CHAN_CO2:
		val->val1 = data->co2_ppm;
		val->val2 = 0;
		break;
	case SENSOR_CHAN_AMBIENT_TEMP:
		/* T = -45 + 175 * raw / 65535 */
		stcc4_micro_to_val(-45000000LL + 175000000LL * data->temp_raw / UINT16_MAX, val);
		break;
	case SENSOR_CHAN_HUMIDITY:
		/* RH = -6 + 125 * raw / 65535 */
		stcc4_micro_to_val(-6000000LL + 125000000LL * data->rh_raw / UINT16_MAX, val);
		break;
	default:
		return -ENOTSUP;
	}

	return 0;
}

/** @brief Convert centi-units to a raw word: raw = (centi + offset) * 65535 / span, clamped. */
static uint16_t stcc4_centi_to_raw(int32_t centi, int32_t offset, int32_t span)
{
	int64_t num = ((int64_t)centi + offset) * UINT16_MAX;
	int64_t raw;

	if (num <= 0) {
		return 0;
	}
	raw = (num + span / 2) / span;

	return (uint16_t)MIN(raw, (int64_t)UINT16_MAX);
}

/** @brief Send temperature and humidity for compensation, handling a sleeping sensor. */
static int stcc4_set_rht_compensation(const struct device *dev, const struct sensor_value *val)
{
	struct stcc4_data *data = dev->data;
	bool was_asleep = (data->mode == STCC4_MODE_SLEEP);
	uint16_t words[2];
	int ret;

	/* T raw = (T + 45) * 65535 / 175, RH raw = (RH + 6) * 65535 / 125; inputs in 0.01 units */
	words[0] = stcc4_centi_to_raw(val->val1, 4500, 17500);
	words[1] = stcc4_centi_to_raw(val->val2, 600, 12500);

	if (was_asleep) {
		ret = stcc4_set_mode(dev, STCC4_MODE_IDLE);
		if (ret < 0) {
			return ret;
		}
	}

	ret = stcc4_write_cmd(dev, STCC4_CMD_SET_RHT_COMPENSATION, words, ARRAY_SIZE(words));
	if (ret == 0) {
		k_msleep(STCC4_DELAY_RHT_MS);
	}

	if (was_asleep) {
		int sleep_ret = stcc4_set_mode(dev, STCC4_MODE_SLEEP);

		if (ret == 0) {
			ret = sleep_ret;
		}
	}

	return ret;
}

/** @brief Run a forced recalibration against a reference concentration in ppm. */
static int stcc4_forced_recalibration(const struct device *dev, int32_t target_ppm)
{
	struct stcc4_data *data = dev->data;
	uint16_t word;
	int ret;

	if (data->mode == STCC4_MODE_CONTINUOUS) {
		return -EBUSY;
	}
	if (target_ppm < 0 || target_ppm > INT16_MAX) {
		return -EINVAL;
	}

	ret = stcc4_set_mode(dev, STCC4_MODE_IDLE);
	if (ret < 0) {
		return ret;
	}

	word = (uint16_t)target_ppm;
	ret = stcc4_write_cmd(dev, STCC4_CMD_FORCED_RECALIBRATION, &word, 1);
	if (ret < 0) {
		return ret;
	}
	k_msleep(STCC4_DELAY_FRC_MS);

	ret = stcc4_read_words(dev, &word, 1);
	if (ret < 0) {
		return ret;
	}
	if (word == STCC4_FRC_FAILED) {
		LOG_ERR("Forced recalibration failed");
		return -EIO;
	}

	/*
	 * UNVERIFIED: the offset of 32768 is how other Sensirion CO2 sensors
	 * (SCD4x) encode this word. The vendor code this driver was derived
	 * from only documents "0xFFFF on failure". Check against the STCC4
	 * data sheet. The value is informational only (attr_get); the
	 * recalibration itself does not depend on it.
	 */
	data->frc_correction = (int16_t)((int32_t)word - STCC4_FRC_OFFSET);

	return 0;
}

/** @brief Set a standard or STCC4 specific attribute. */
static int stcc4_attr_set(const struct device *dev, enum sensor_channel chan,
			  enum sensor_attribute attr, const struct sensor_value *val)
{
	switch ((int)attr) {
	case STCC4_ATTR_MODE:
		if (val->val1 < STCC4_MODE_SLEEP || val->val1 > STCC4_MODE_CONTINUOUS) {
			return -EINVAL;
		}
		return stcc4_set_mode(dev, (enum stcc4_mode)val->val1);
	case STCC4_ATTR_RHT_COMPENSATION:
		return stcc4_set_rht_compensation(dev, val);
	case STCC4_ATTR_FORCED_RECALIBRATION:
		return stcc4_forced_recalibration(dev, val->val1);
	default:
		return -ENOTSUP;
	}
}

/** @brief Get a standard or STCC4 specific attribute. */
static int stcc4_attr_get(const struct device *dev, enum sensor_channel chan,
			  enum sensor_attribute attr, struct sensor_value *val)
{
	const struct stcc4_data *data = dev->data;

	switch ((int)attr) {
	case STCC4_ATTR_MODE:
		val->val1 = data->mode;
		val->val2 = 0;
		return 0;
	case STCC4_ATTR_FORCED_RECALIBRATION:
		val->val1 = data->frc_correction;
		val->val2 = 0;
		return 0;
	default:
		return -ENOTSUP;
	}
}

#ifdef CONFIG_PM_DEVICE
/** @brief Device power management: suspend = sleep mode, resume = idle mode. */
static int stcc4_pm_action(const struct device *dev, enum pm_device_action action)
{
	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		return stcc4_set_mode(dev, STCC4_MODE_SLEEP);
	case PM_DEVICE_ACTION_RESUME:
		return stcc4_set_mode(dev, STCC4_MODE_IDLE);
	default:
		return -ENOTSUP;
	}
}
#endif /* CONFIG_PM_DEVICE */

/**
 * @brief Bring the sensor into a defined state (sleep mode).
 *
 * The sensor can be asleep or still measuring after an MCU reset, so wake it, stop a possibly
 * running continuous measurement, check the product id and put it to sleep. Blocking time:
 * 5 ms wake-up + 1200 ms stop (only if the sensor acknowledged the stop command, i.e. it was
 * awake) + 1 ms product id + 2 ms sleep, at most about 1.2 s. The stop delay is the datasheet
 * minimum (one measurement interval plus clock tolerance).
 */
static int stcc4_init(const struct device *dev)
{
	const struct stcc4_config *cfg = dev->config;
	struct stcc4_data *data = dev->data;
	uint16_t id[STCC4_ID_WORDS];
	int ret;

	if (!i2c_is_ready_dt(&cfg->bus)) {
		LOG_ERR("I2C bus not ready");
		return -ENODEV;
	}

	stcc4_wake_up(dev);
	(void)stcc4_stop_continuous(dev);

	ret = stcc4_write_cmd(dev, STCC4_CMD_GET_PRODUCT_ID, NULL, 0);
	if (ret == 0) {
		k_msleep(STCC4_DELAY_READ_MS);
		ret = stcc4_read_words(dev, id, ARRAY_SIZE(id));
	}
	if (ret < 0) {
		LOG_ERR("No answer from sensor (%d)", ret);
		return -ENODEV;
	}
	LOG_DBG("Product id 0x%04x%04x", id[0], id[1]);

	data->mode = STCC4_MODE_IDLE;
	return stcc4_set_mode(dev, STCC4_MODE_SLEEP);
}

static DEVICE_API(sensor, stcc4_api) = {
	.sample_fetch = stcc4_sample_fetch,
	.channel_get = stcc4_channel_get,
	.attr_set = stcc4_attr_set,
	.attr_get = stcc4_attr_get,
};

#define STCC4_DEFINE(n)								\
	static struct stcc4_data stcc4_data_##n;				\
	static const struct stcc4_config stcc4_config_##n = {			\
		.bus = I2C_DT_SPEC_INST_GET(n),					\
	};									\
	PM_DEVICE_DT_INST_DEFINE(n, stcc4_pm_action);				\
	SENSOR_DEVICE_DT_INST_DEFINE(n, stcc4_init, PM_DEVICE_DT_INST_GET(n),	\
				     &stcc4_data_##n, &stcc4_config_##n, POST_KERNEL,	\
				     CONFIG_SENSOR_INIT_PRIORITY, &stcc4_api);

DT_INST_FOREACH_STATUS_OKAY(STCC4_DEFINE)
