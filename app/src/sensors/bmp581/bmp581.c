/*
 * BMP581: barometric pressure and temperature.
 *
 * Start-up, oversampling, IIR filter and power mode go through the Zephyr
 * driver "bosch,bmp581". Three things the driver does not offer are done
 * here with direct register accesses on the same I2C device:
 *  - the data-ready interrupt (the driver has no trigger API, only RTIO
 *    streaming, which would need an extra thread and memory pool),
 *  - reading a sample at full resolution (the driver rounds the pressure
 *    to 1 Pa, the sensor resolves 1/64 Pa),
 *  - deep standby, the lowest power state (the driver refuses it).
 *
 * Streaming: the sensor runs in continuous mode, as fast as the chosen
 * oversampling allows (about 500 Hz at 1x). Every data-ready edge is time
 * stamped in the interrupt handler and read out on the sensor work queue.
 *
 * Configuration (cddf1008): [0] enable, [1] pressure oversampling 0..7
 *                           (1x..128x), [2] IIR filter 0..7
 * Data (cddf1007): pressure [hPa], temperature [degC], t [s] as float32,
 *                  1 to 10 such frames per notification
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/bmp581_user.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "app/app_time.h"
#include "sensors/bmp581/bmp581_cfg.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

#define BMP_NODE DT_ALIAS(pressure_sensor)

#define CFG_ENABLE BMP581_CFG_ENABLE
#define CFG_OSR    BMP581_CFG_OSR
#define CFG_IIR    BMP581_CFG_IIR

/* Registers and bits used directly, see the BMP581 data sheet. */
#define REG_INT_CONFIG     0x14
#define REG_INT_SOURCE     0x15
#define REG_FIFO_SEL       0x18
#define REG_TEMP_DATA_XLSB 0x1D
#define REG_DSP_IIR        0x31
#define REG_ODR_CONFIG     0x37

#define INT_CONFIG_PULSED_HIGH_PUSHPULL_EN (BIT(1) | BIT(3))
#define INT_SOURCE_DRDY                    BIT(0)
/* deep standby allowed (bit 7 clear), ODR 1 Hz (0x1C << 2), standby mode */
#define ODR_CONFIG_DEEP_STANDBY            0x70

#define FRAME_SIZE 12
#define MAX_FRAMES 10

/* Settings of the single readings for the datalogger. */
#define LOG_OSR_PRESSURE 4 /* 16x */
#define LOG_READ_TIMEOUT K_MSEC(60)

static const struct device *const dev = DEVICE_DT_GET(BMP_NODE);
static const struct i2c_dt_spec bus = I2C_DT_SPEC_GET(BMP_NODE);
static const struct gpio_dt_spec int_gpio = GPIO_DT_SPEC_GET(BMP_NODE, int_gpios);

static struct gpio_callback int_cb;
static struct k_work sample_work;
static K_SEM_DEFINE(drdy_sem, 0, 1);

/* Written in the interrupt handler, read on the work queue. */
static struct k_spinlock drdy_lock;
static int64_t drdy_ticks;
static bool streaming;

static uint8_t packet[MAX_FRAMES * FRAME_SIZE];
static uint8_t frames;
static uint8_t frames_per_packet = 1;

static void drdy_handler(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	k_spinlock_key_t key = k_spin_lock(&drdy_lock);

	drdy_ticks = k_uptime_ticks();
	k_spin_unlock(&drdy_lock, key);

	if (streaming) {
		k_work_submit_to_queue(phyfob_sensor_workq(), &sample_work);
	} else {
		k_sem_give(&drdy_sem);
	}
}

static int read_sample(float *pressure_hpa, float *temperature_c)
{
	uint8_t raw[6];
	int err = i2c_burst_read_dt(&bus, REG_TEMP_DATA_XLSB, raw, sizeof(raw));

	if (err != 0) {
		return err;
	}

	/* temperature: 24 bit signed, 1/65536 degC per LSB
	 * pressure:    24 bit unsigned, 1/64 Pa per LSB */
	int32_t raw_t = (int32_t)(sys_get_le24(&raw[0]) << 8) >> 8;
	uint32_t raw_p = sys_get_le24(&raw[3]);

	*temperature_c = (float)raw_t / 65536.0f;
	*pressure_hpa = (float)raw_p / 6400.0f;
	return 0;
}

static void sample_work_handler(struct k_work *work)
{
	float pressure, temperature;
	int64_t ticks;

	/* Take the time of the edge before the bus access. At 500 Hz reading
	 * takes about half a sample period, so the next edge often arrives
	 * meanwhile; taken afterwards, this sample would carry its time. */
	k_spinlock_key_t key = k_spin_lock(&drdy_lock);

	ticks = drdy_ticks;
	k_spin_unlock(&drdy_lock, key);

	if (!streaming || !phyfob_sensor_running() || read_sample(&pressure, &temperature) != 0) {
		return;
	}

	uint8_t *pos = &packet[frames * FRAME_SIZE];

	pos = phyfob_put_float(pos, pressure);
	pos = phyfob_put_float(pos, temperature);
	pos = phyfob_put_float(pos, app_time_from_ticks(ticks));

	if (++frames >= frames_per_packet) {
		phyfob_sensor_publish(STREAM_BMP581, packet, frames * FRAME_SIZE);
		frames = 0;
	}
}

static int set_power_mode(enum bmp5_powermode mode)
{
	const struct sensor_value val = {.val1 = mode};

	return sensor_attr_set(dev, SENSOR_CHAN_ALL, (enum sensor_attribute)BMP5_ATTR_POWER_MODE,
			       &val);
}

/* Lowest power state. The sensor enters it from standby on its own once
 * deep standby is allowed, the IIR filter is bypassed and the FIFO is off. */
static int deep_standby(void)
{
	int err = set_power_mode(BMP5_POWERMODE_STANDBY);

	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_ODR_CONFIG, ODR_CONFIG_DEEP_STANDBY);
	}
	if (err == 0) {
		err = i2c_reg_update_byte_dt(&bus, REG_DSP_IIR, 0x3F, 0);
	}
	if (err == 0) {
		err = i2c_reg_update_byte_dt(&bus, REG_FIFO_SEL, 0x03, 0);
	}
	return err;
}

/* Oversampling, filter and interrupt; leaves the sensor in standby. */
static int configure(uint8_t osr_p, uint8_t iir_p)
{
	/* More temperature oversampling only where the pressure oversampling
	 * is high enough to benefit from it (same table as v1). */
	const struct sensor_value osr_press = {.val1 = osr_p, .val2 = 1 /* pressure on */};
	const struct sensor_value osr_temp = {.val1 = (osr_p > 4) ? osr_p - 4 : 0};
	/* val1: temperature filter (coefficient 1 as in v1), val2: pressure */
	const struct sensor_value iir = {.val1 = (iir_p != 0) ? 1 : 0, .val2 = iir_p};
	int err = set_power_mode(BMP5_POWERMODE_STANDBY);

	if (err == 0) {
		err = sensor_attr_set(dev, SENSOR_CHAN_PRESS, SENSOR_ATTR_OVERSAMPLING, &osr_press);
	}
	if (err == 0) {
		err = sensor_attr_set(dev, SENSOR_CHAN_AMBIENT_TEMP, SENSOR_ATTR_OVERSAMPLING,
				      &osr_temp);
	}
	if (err == 0) {
		err = sensor_attr_set(dev, SENSOR_CHAN_ALL,
				      (enum sensor_attribute)BMP5_ATTR_IIR_CONFIG, &iir);
	}
	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_INT_CONFIG,
					    INT_CONFIG_PULSED_HIGH_PUSHPULL_EN);
	}
	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_INT_SOURCE, INT_SOURCE_DRDY);
	}
	return err;
}

static int bmp581_stop(void)
{
	streaming = false;
	(void)gpio_pin_interrupt_configure_dt(&int_gpio, GPIO_INT_DISABLE);
	frames = 0;
	return deep_standby();
}

static int bmp581_init(void)
{
	int err;

	k_work_init(&sample_work, sample_work_handler);

	if (!device_is_ready(dev) || !gpio_is_ready_dt(&int_gpio)) {
		return -ENODEV;
	}

	err = gpio_pin_configure_dt(&int_gpio, GPIO_INPUT);
	if (err != 0) {
		return err;
	}
	gpio_init_callback(&int_cb, drdy_handler, BIT(int_gpio.pin));
	err = gpio_add_callback(int_gpio.port, &int_cb);
	if (err != 0) {
		return err;
	}
	return bmp581_stop();
}

static int bmp581_validate(const uint8_t *cfg, size_t len)
{
	return bmp581_cfg_validate(cfg, len);
}

static int bmp581_apply_config(const uint8_t *cfg, size_t len)
{
	/* Low oversampling means a high rate: pack more frames, so the
	 * number of notifications stays moderate (same table as v1). */
	static const uint8_t frames_by_osr[] = {10, 6, 4, 3, 2, 1, 1, 1};
	uint8_t osr = (len > CFG_OSR) ? cfg[CFG_OSR] : 0;
	uint8_t iir = (len > CFG_IIR) ? cfg[CFG_IIR] : 0;
	int err = bmp581_stop();

	if (err != 0 || !cfg[CFG_ENABLE]) {
		return err;
	}

	err = configure(osr, iir);
	if (err != 0) {
		return err;
	}

	frames_per_packet = frames_by_osr[osr];
	streaming = true;
	(void)gpio_pin_interrupt_configure_dt(&int_gpio, GPIO_INT_EDGE_TO_ACTIVE);
	return set_power_mode(BMP5_POWERMODE_CONTINUOUS);
}

static void bmp581_run_started(void)
{
	frames = 0;
}

static int bmp581_read_once(struct phyfob_sample *out)
{
	float temperature;
	int err = configure(LOG_OSR_PRESSURE, 0);

	if (err != 0) {
		return err;
	}

	/* One conversion in forced mode; the data-ready edge ends the wait.
	 * The timeout only matters if the edge got lost - by then the
	 * conversion is long finished and the data is valid either way. */
	k_sem_reset(&drdy_sem);
	(void)gpio_pin_interrupt_configure_dt(&int_gpio, GPIO_INT_EDGE_TO_ACTIVE);
	err = set_power_mode(BMP5_POWERMODE_FORCED);
	if (err == 0) {
		(void)k_sem_take(&drdy_sem, LOG_READ_TIMEOUT);
		err = read_sample(&out->pressure_hpa, &temperature);
	}
	(void)bmp581_stop();
	return err;
}

static uint16_t bmp581_max_conn_interval_ms(const uint8_t *cfg, size_t len)
{
	if (len <= CFG_ENABLE || !cfg[CFG_ENABLE]) {
		return 0;
	}
	/* up to 32x the sensor sends about 45 to 60 packets per second */
	return (len > CFG_OSR && cfg[CFG_OSR] > 5) ? 100 : 30;
}

static const struct phyfob_sensor_ops bmp581_ops = {
	.init = bmp581_init,
	.validate = bmp581_validate,
	.apply_config = bmp581_apply_config,
	.stop = bmp581_stop,
	.run_started = bmp581_run_started,
	.read_once = bmp581_read_once,
	.max_conn_interval_ms = bmp581_max_conn_interval_ms,
};

PHYFOB_SENSOR_DEFINE(bmp581, SENSOR_ID_BMP581, LOG_SENSOR_PRESSURE, &bmp581_ops, 0x00, 0x00, 0x01);
