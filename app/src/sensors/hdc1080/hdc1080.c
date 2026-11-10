/*
 * HDC1080: temperature and relative humidity.
 *
 * Uses the Zephyr driver "ti,hdc". The sensor has no interrupt pin on this
 * board, so a delayable work item takes one reading per interval.
 *
 * Configuration (cddf1006): [0] enable, [1] interval in units of 100 ms
 * Data          (cddf1005): temperature [degC], humidity [%RH], t [s] as float32
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "app/app_time.h"
#include "sensors/hdc1080/hdc1080_cfg.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

#define CFG_ENABLE   HDC1080_CFG_ENABLE
#define CFG_INTERVAL HDC1080_CFG_INTERVAL

/* A conversion of both values takes about 13 ms. */
#define MIN_INTERVAL_MS     300
#define DEFAULT_INTERVAL_MS 1000
/* The sensor answers 15 ms after power-up at the earliest. */
#define POWER_UP_DELAY_MS   20

static const struct device *const dev = DEVICE_DT_GET(DT_ALIAS(humidity_sensor));

static struct k_work_delayable sample_work;
static uint32_t interval_ms = DEFAULT_INTERVAL_MS;
static uint32_t failed_reads;

/* One blocking measurement. A failed read is repeated once; a value is only
 * ever returned if the sensor delivered it (v1 passed on -40 degC / 100 %
 * when a read had failed). */
static int measure(float *temperature, float *humidity)
{
	struct sensor_value t, rh;
	int err = -EIO;

	for (int attempt = 0; attempt < 2 && err != 0; attempt++) {
		err = sensor_sample_fetch(dev);
	}
	if (err != 0) {
		failed_reads++;
		LOG_WRN("hdc1080: read failed (%d), %u so far", err, failed_reads);
		return err;
	}

	(void)sensor_channel_get(dev, SENSOR_CHAN_AMBIENT_TEMP, &t);
	(void)sensor_channel_get(dev, SENSOR_CHAN_HUMIDITY, &rh);
	*temperature = sensor_value_to_float(&t);
	*humidity = sensor_value_to_float(&rh);
	return 0;
}

static void sample_work_handler(struct k_work *work)
{
	int64_t ticks = k_uptime_ticks();
	uint8_t packet[12];
	float temperature, humidity;

	/* Schedule first, so the time a measurement takes does not add up. */
	k_work_schedule_for_queue(phyfob_sensor_workq(), &sample_work, K_MSEC(interval_ms));

	if (!phyfob_sensor_running() || measure(&temperature, &humidity) != 0) {
		return;
	}

	uint8_t *pos = packet;

	pos = phyfob_put_float(pos, temperature);
	pos = phyfob_put_float(pos, humidity);
	pos = phyfob_put_float(pos, app_time_from_ticks(ticks));
	phyfob_sensor_publish(STREAM_HDC1080, packet, sizeof(packet));
}

static int hdc1080_init(void)
{
	k_work_init_delayable(&sample_work, sample_work_handler);

	/* The node is marked zephyr,deferred-init: the driver's own probe at
	 * boot would come too early (that was the "Failed to get correct
	 * manufacturer ID" message of v1). */
	k_msleep(POWER_UP_DELAY_MS);
	(void)device_init(dev);

	return device_is_ready(dev) ? 0 : -ENODEV;
}

static int hdc1080_validate(const uint8_t *cfg, size_t len)
{
	return hdc1080_cfg_validate(cfg, len);
}

static int hdc1080_stop(void)
{
	(void)k_work_cancel_delayable(&sample_work);
	return 0;
}

static int hdc1080_apply_config(const uint8_t *cfg, size_t len)
{
	hdc1080_stop();

	if (len > CFG_INTERVAL) {
		interval_ms = MAX(cfg[CFG_INTERVAL] * 100U, MIN_INTERVAL_MS);
	}
	if (cfg[CFG_ENABLE]) {
		k_work_schedule_for_queue(phyfob_sensor_workq(), &sample_work,
					  K_MSEC(interval_ms));
	}
	return 0;
}

static int hdc1080_read_once(struct phyfob_sample *out)
{
	return measure(&out->temperature_c, &out->humidity_rh);
}

static uint16_t hdc1080_max_conn_interval_ms(const uint8_t *cfg, size_t len)
{
	return (len > CFG_ENABLE && cfg[CFG_ENABLE]) ? 1000 : 0;
}

static const struct phyfob_sensor_ops hdc1080_ops = {
	.init = hdc1080_init,
	.validate = hdc1080_validate,
	.apply_config = hdc1080_apply_config,
	.stop = hdc1080_stop,
	.read_once = hdc1080_read_once,
	.max_conn_interval_ms = hdc1080_max_conn_interval_ms,
};

PHYFOB_SENSOR_DEFINE(hdc1080, SENSOR_ID_HDC1080, LOG_SENSOR_TEMPERATURE | LOG_SENSOR_HUMIDITY,
		     &hdc1080_ops, 0x00, 0x0A);
