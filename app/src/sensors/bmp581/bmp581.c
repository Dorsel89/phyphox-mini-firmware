/*
 * BMP581: barometric pressure and temperature.
 *
 * The module talks to the sensor with plain register accesses over I2C and
 * does not use the Zephyr driver "bosch,bmp581" (CONFIG_BMP581=n, only the
 * devicetree binding is shared):
 *  - on the nRF52 the driver cannot write a register: it sends register
 *    address and value as two RTIO write requests, and the I2C driver starts
 *    each of them with its own start condition. The sensor then takes the
 *    value for a register address; the soft reset at start-up never happens
 *    and the driver gives up ("Failed to perform soft-reset: -14", seen on
 *    the board with NCS v3.4.2),
 *  - it has no trigger API for the data-ready interrupt, rounds the pressure
 *    to 1 Pa (the sensor resolves 1/64 Pa) and refuses deep standby.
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
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include "app/app_time.h"
#include "sensors/bmp581/bmp581_cfg.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

#define BMP_NODE DT_ALIAS(pressure_sensor)

#define CFG_ENABLE BMP581_CFG_ENABLE
#define CFG_OSR    BMP581_CFG_OSR
#define CFG_IIR    BMP581_CFG_IIR

/* Registers and bits, see the BMP581 data sheet. */
#define REG_CHIP_ID        0x01
#define REG_INT_CONFIG     0x14
#define REG_INT_SOURCE     0x15
#define REG_FIFO_SEL       0x18
#define REG_TEMP_DATA_XLSB 0x1D
#define REG_INT_STATUS     0x27
#define REG_STATUS         0x28
#define REG_DSP_CONFIG     0x30
#define REG_DSP_IIR        0x31
#define REG_OSR_CONFIG     0x36
#define REG_ODR_CONFIG     0x37
#define REG_CMD            0x7E

#define CHIP_ID_PRIM   0x50
#define CHIP_ID_SEC    0x51
#define CMD_SOFT_RESET 0xB6

#define STATUS_NVM_RDY BIT(1)
#define STATUS_NVM_ERR BIT(2)
#define INT_STATUS_POR BIT(4) /* power-on or soft reset complete */

#define INT_CONFIG_PULSED_HIGH_PUSHPULL_EN (BIT(1) | BIT(3))
#define INT_SOURCE_DRDY                    BIT(0)

/* Data registers show the IIR filtered values (temperature, pressure). */
#define DSP_CONFIG_SHADOW_IIR (BIT(3) | BIT(5))

#define OSR_CONFIG_PRESS_EN BIT(6)

/* ODR_CONFIG: [1:0] power mode, [6:2] output data rate (only used in normal
 * mode, 0x1C = 1 Hz), [7] deep standby disabled. */
#define MODE_STANDBY    0x00
#define MODE_FORCED     0x02
#define MODE_CONTINUOUS 0x03
#define ODR_1HZ         (0x1C << 2)
#define ODR_DEEP_DIS    BIT(7)

#define T_SOFT_RESET_US 2000
#define T_STANDBY_US    2500
#define INIT_ATTEMPTS   3

#define FRAME_SIZE 12
#define MAX_FRAMES 10

/* Settings of the single readings for the datalogger. */
#define LOG_OSR_PRESSURE 4 /* 16x */
#define LOG_READ_TIMEOUT K_MSEC(60)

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

/* Standby with deep standby disabled. Settings can only be changed here, and
 * every change of the power mode has to pass through it. */
static int standby(void)
{
	int err = i2c_reg_write_byte_dt(&bus, REG_ODR_CONFIG,
					ODR_DEEP_DIS | ODR_1HZ | MODE_STANDBY);

	if (err == 0) {
		k_usleep(T_STANDBY_US);
	}
	return err;
}

/* Starts measuring; the sensor has to be in standby(). */
static int start_mode(uint8_t mode)
{
	return i2c_reg_write_byte_dt(&bus, REG_ODR_CONFIG, ODR_DEEP_DIS | ODR_1HZ | mode);
}

/* Lowest power state. The sensor enters it from standby on its own once
 * deep standby is allowed, the output data rate is below 5 Hz, the IIR
 * filter is bypassed and the FIFO is off. */
static int deep_standby(void)
{
	int err = standby();

	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_DSP_IIR, 0);
	}
	if (err == 0) {
		err = i2c_reg_update_byte_dt(&bus, REG_FIFO_SEL, 0x03, 0);
	}
	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_ODR_CONFIG, ODR_1HZ | MODE_STANDBY);
	}
	return err;
}

/* Oversampling, filter and interrupt; leaves the sensor in standby. */
static int configure(uint8_t osr_p, uint8_t iir_p)
{
	/* More temperature oversampling only where the pressure oversampling
	 * is high enough to benefit from it (same table as v1). */
	uint8_t osr_t = (osr_p > 4) ? osr_p - 4 : 0;
	/* temperature filter: coefficient 1 as in v1, off without a pressure filter */
	uint8_t iir_t = (iir_p != 0) ? 1 : 0;
	int err = standby();

	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_OSR_CONFIG,
					    OSR_CONFIG_PRESS_EN | (osr_p << 3) | osr_t);
	}
	if (err == 0) {
		err = i2c_reg_update_byte_dt(&bus, REG_DSP_CONFIG, DSP_CONFIG_SHADOW_IIR,
					     DSP_CONFIG_SHADOW_IIR);
	}
	if (err == 0) {
		err = i2c_reg_write_byte_dt(&bus, REG_DSP_IIR, (iir_p << 3) | iir_t);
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

/* Soft reset, then check that the sensor answers and is intact. */
static int reset_and_probe(void)
{
	uint8_t id, status, int_status;
	int err = i2c_reg_write_byte_dt(&bus, REG_CMD, CMD_SOFT_RESET);

	if (err != 0) {
		return err;
	}
	k_usleep(T_SOFT_RESET_US);

	err = i2c_reg_read_byte_dt(&bus, REG_CHIP_ID, &id);
	if (err == 0) {
		err = i2c_reg_read_byte_dt(&bus, REG_STATUS, &status);
	}
	if (err == 0) {
		/* reading clears the flags */
		err = i2c_reg_read_byte_dt(&bus, REG_INT_STATUS, &int_status);
	}
	if (err != 0) {
		return err;
	}
	if (id != CHIP_ID_PRIM && id != CHIP_ID_SEC) {
		LOG_ERR("bmp581: unexpected chip id 0x%02x", id);
		return -ENODEV;
	}
	if ((status & STATUS_NVM_RDY) == 0 || (status & STATUS_NVM_ERR) != 0 ||
	    (int_status & INT_STATUS_POR) == 0) {
		LOG_WRN("bmp581: not ready after reset (status 0x%02x, int 0x%02x)", status,
			int_status);
		return -EIO;
	}
	return 0;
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
	int err = -ENODEV;

	k_work_init(&sample_work, sample_work_handler);

	if (!i2c_is_ready_dt(&bus) || !gpio_is_ready_dt(&int_gpio)) {
		return -ENODEV;
	}

	for (int attempt = 0; attempt < INIT_ATTEMPTS && err != 0; attempt++) {
		err = reset_and_probe();
	}
	if (err != 0) {
		return err;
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
	return start_mode(MODE_CONTINUOUS);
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
	err = start_mode(MODE_FORCED);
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
