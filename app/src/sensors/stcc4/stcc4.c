/*
 * STCC4: CO2 concentration.
 *
 * Uses the out-of-tree Zephyr driver drivers/sensor/stcc4. While streaming
 * the sensor runs in its continuous mode (one result per second); for the
 * datalogger it takes single shots and sleeps in between.
 *
 * Configuration (cddf100c):
 *   [0] 0 = off, 1 = on, 2 = forced recalibration
 *   [1] on: interval in units of 100 ms (at least 1 s)
 *       recalibration: reference concentration in units of 10 ppm
 * Data (cddf100b): CO2 [ppm], t [s] as float32
 */

#include <errno.h>
#include <math.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <drivers/sensor/stcc4.h>

#include "app/app_time.h"
#include "sensors/sensor_common.h"
#include "sensors/stcc4/stcc4_cfg.h"

LOG_MODULE_DECLARE(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

#define CFG_ENABLE STCC4_CFG_ENABLE
#define CFG_PARAM  STCC4_CFG_PARAM

#define ENABLE_OFF         STCC4_ENABLE_OFF
#define ENABLE_ON          STCC4_ENABLE_ON
#define ENABLE_CALIBRATION STCC4_ENABLE_CALIBRATION

/* Continuous mode delivers one result per second. */
#define MIN_INTERVAL_MS 1000
/* The sensor measures this long before a forced recalibration. */
#define CALIBRATION_WARMUP K_SECONDS(30)

static const struct device *const dev = DEVICE_DT_GET(DT_ALIAS(co2_sensor));

static struct k_work_delayable sample_work;
static struct k_work_delayable calibration_work;
static uint32_t interval_ms = MIN_INTERVAL_MS;
static uint16_t calibration_ppm;

static int set_mode(enum stcc4_mode mode)
{
	const struct sensor_value val = {.val1 = mode};

	return sensor_attr_set(dev, SENSOR_CHAN_CO2, (enum sensor_attribute)STCC4_ATTR_MODE,
			       &val);
}

static void sample_work_handler(struct k_work *work)
{
	int64_t ticks = k_uptime_ticks();
	struct sensor_value co2;
	uint8_t packet[8];

	k_work_schedule_for_queue(phyfob_sensor_workq(), &sample_work, K_MSEC(interval_ms));

	/* No new result yet, or the read failed: send nothing rather than a
	 * made-up value. */
	if (!phyfob_sensor_running() || sensor_sample_fetch(dev) != 0) {
		return;
	}
	(void)sensor_channel_get(dev, SENSOR_CHAN_CO2, &co2);

	uint8_t *pos = packet;

	pos = phyfob_put_float(pos, sensor_value_to_float(&co2));
	pos = phyfob_put_float(pos, app_time_from_ticks(ticks));
	phyfob_sensor_publish(STREAM_STCC4, packet, sizeof(packet));
}

static void calibration_work_handler(struct k_work *work)
{
	const struct sensor_value target = {.val1 = calibration_ppm};
	int err;

	/* The recalibration command is only accepted while not measuring.
	 * Leaving continuous mode takes the sensor 1.2 s. */
	(void)k_work_cancel_delayable(&sample_work);
	(void)set_mode(STCC4_MODE_IDLE);
	err = sensor_attr_set(dev, SENSOR_CHAN_CO2,
			      (enum sensor_attribute)STCC4_ATTR_FORCED_RECALIBRATION, &target);
	LOG_INF("stcc4: recalibration to %u ppm %s (%d)", calibration_ppm,
		err ? "failed" : "done", err);

	/* Carry on measuring, so the client sees the corrected values. */
	(void)set_mode(STCC4_MODE_CONTINUOUS);
	k_work_schedule_for_queue(phyfob_sensor_workq(), &sample_work, K_MSEC(interval_ms));
}

static int stcc4_module_init(void)
{
	k_work_init_delayable(&sample_work, sample_work_handler);
	k_work_init_delayable(&calibration_work, calibration_work_handler);

	/* zephyr,deferred-init, see the board devicetree. The driver leaves
	 * the sensor asleep. */
	(void)device_init(dev);

	return device_is_ready(dev) ? 0 : -ENODEV;
}

static int stcc4_validate(const uint8_t *cfg, size_t len)
{
	return stcc4_cfg_validate(cfg, len);
}

static int stcc4_stop(void)
{
	(void)k_work_cancel_delayable(&sample_work);
	(void)k_work_cancel_delayable(&calibration_work);
	return set_mode(STCC4_MODE_SLEEP);
}

static int stcc4_apply_config(const uint8_t *cfg, size_t len)
{
	int err;

	(void)k_work_cancel_delayable(&sample_work);
	(void)k_work_cancel_delayable(&calibration_work);

	if (cfg[CFG_ENABLE] == ENABLE_OFF) {
		return set_mode(STCC4_MODE_SLEEP);
	}

	if (cfg[CFG_ENABLE] == ENABLE_CALIBRATION) {
		interval_ms = MIN_INTERVAL_MS;
		calibration_ppm = cfg[CFG_PARAM] * 10U;
		k_work_schedule_for_queue(phyfob_sensor_workq(), &calibration_work,
					  CALIBRATION_WARMUP);
	} else if (len > CFG_PARAM) {
		interval_ms = MAX(cfg[CFG_PARAM] * 100U, MIN_INTERVAL_MS);
	}

	err = set_mode(STCC4_MODE_CONTINUOUS);
	k_work_schedule_for_queue(phyfob_sensor_workq(), &sample_work, K_MSEC(interval_ms));
	return err;
}

static int stcc4_read_once(struct phyfob_sample *out)
{
	struct sensor_value co2;
	int err;

	/* The HDC1080 was read just before (see read_work_handler() in
	 * sensor_common.c). Its values let the sensor compensate the
	 * influence of temperature and humidity on the reading. */
	if (!isnan(out->temperature_c) && !isnan(out->humidity_rh)) {
		const struct sensor_value rht = {
			.val1 = (int32_t)(out->temperature_c * 100.0f),
			.val2 = (int32_t)(out->humidity_rh * 100.0f),
		};

		(void)sensor_attr_set(dev, SENSOR_CHAN_CO2,
				      (enum sensor_attribute)STCC4_ATTR_RHT_COMPENSATION, &rht);
	}

	/* Asleep: the driver wakes the sensor, takes a single shot (0.5 s)
	 * and puts it back to sleep. */
	err = sensor_sample_fetch(dev);
	if (err != 0) {
		return err;
	}
	(void)sensor_channel_get(dev, SENSOR_CHAN_CO2, &co2);
	out->co2_ppm = sensor_value_to_float(&co2);
	return 0;
}

static uint16_t stcc4_max_conn_interval_ms(const uint8_t *cfg, size_t len)
{
	return (len > CFG_ENABLE && cfg[CFG_ENABLE] != ENABLE_OFF) ? 1000 : 0;
}

static const struct phyfob_sensor_ops stcc4_ops = {
	.init = stcc4_module_init,
	.validate = stcc4_validate,
	.apply_config = stcc4_apply_config,
	.stop = stcc4_stop,
	.read_once = stcc4_read_once,
	.max_conn_interval_ms = stcc4_max_conn_interval_ms,
};

PHYFOB_SENSOR_DEFINE(stcc4, SENSOR_ID_STCC4, LOG_SENSOR_CO2, &stcc4_ops, 0x00, 0x0A);
