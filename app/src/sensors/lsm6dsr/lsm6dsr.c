/*
 * LSM6DSR: acceleration and angular rate.
 *
 * There is no Zephyr sensor driver for this chip; the module talks to it
 * through ST's register library (hal_st, "stmemsc").
 *
 * How it works (differs from v1, which woke the MCU for every sample):
 * the sensor collects samples in its FIFO and raises INT1 when as many are
 * waiting as fit into one notification (the "watermark"). The MCU then reads
 * them in one go. At 6.6 kHz that is one wake-up per 40 samples.
 *
 * Time stamps: the FIFO delivers samples without time. The moment of the
 * watermark interrupt is the time of the newest sample then in the FIFO;
 * all other samples are placed from there with the sample period, which is
 * measured over the whole run from interrupt to interrupt (the real rate of
 * the sensor differs from the nominal one by a few percent).
 *
 * Configuration (cddf1002):
 *   [0] enable: bit 0 accelerometer, bit 1 gyroscope
 *   [1] rate 1..10 (12.5 Hz .. 6667 Hz)
 *   [2] accelerometer range, [3] gyroscope range (codes of the chip)
 *   [4] format: 0 = float32 (t, x, y, z per sample), 1 = int16
 *       (one float32 time stamp, then x, y, z per sample)
 *   [5] samples per notification: 1..15 (float) or 1..40 (int16)
 *   [6] ignored ("average" in the v1 experiments)
 * Data: cddf1001 accelerometer [m/s^2 or LSB], cddf1000 gyroscope [deg/s or LSB]
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <lsm6dsr_reg.h>

#include "app/app_time.h"
#include "sensors/lsm6dsr/lsm6dsr_cfg.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

#define IMU_NODE DT_ALIAS(imu)

#define CFG_ENABLE    LSM6DSR_CFG_ENABLE
#define CFG_RATE      LSM6DSR_CFG_RATE
#define CFG_RANGE_ACC LSM6DSR_CFG_RANGE_ACC
#define CFG_RANGE_GYR LSM6DSR_CFG_RANGE_GYR
#define CFG_FORMAT    LSM6DSR_CFG_FORMAT
#define CFG_SAMPLES   LSM6DSR_CFG_SAMPLES
#define CFG_LEN       LSM6DSR_CFG_LEN

#define ENABLE_ACC LSM6DSR_ENABLE_ACC
#define ENABLE_GYR LSM6DSR_ENABLE_GYR

#define FORMAT_FLOAT LSM6DSR_FORMAT_FLOAT
#define FORMAT_INT16 LSM6DSR_FORMAT_INT16

#define RATE_MIN LSM6DSR_RATE_MIN
#define RATE_MAX LSM6DSR_RATE_MAX

#define SAMPLES_MAX_FLOAT LSM6DSR_SAMPLES_MAX_FLOAT
#define SAMPLES_MAX_INT16 LSM6DSR_SAMPLES_MAX_INT16

/* A FIFO word: one tag byte, then x, y, z as int16 little endian. */
#define FIFO_WORD_SIZE  7
#define FIFO_TAG(_byte) ((_byte) >> 3)
#define FIFO_MAX_WORDS  (2 * SAMPLES_MAX_INT16)
/* The FIFO holds 512 words. Close to that, samples have been overwritten. */
#define FIFO_OVERRUN_LEVEL 480

#define PACKET_MAX 244

/* Output data rates in mHz, index = rate code. */
static const uint32_t odr_mhz[RATE_MAX + 1] = {
	0, 12500, 26000, 52000, 104000, 208000, 416000, 833000, 1666000, 3332000, 6667000,
};

struct stream {
	enum data_stream id;
	uint8_t tag;
	/* samples seen since the FIFO was started */
	uint32_t count;
	/* sample count at the newest and at the first usable interrupt */
	uint32_t anchor_n;
	uint32_t ref_n;
	uint8_t packet[PACKET_MAX];
	uint8_t fill;
};

static const struct spi_dt_spec bus =
	SPI_DT_SPEC_GET(IMU_NODE, SPI_WORD_SET(8) | SPI_TRANSFER_MSB);
static const struct gpio_dt_spec irq_gpio = GPIO_DT_SPEC_GET(IMU_NODE, irq_gpios);

static int32_t bus_write(void *handle, uint8_t reg, const uint8_t *data, uint16_t len);
static int32_t bus_read(void *handle, uint8_t reg, uint8_t *data, uint16_t len);
static void bus_delay(uint32_t ms);

static stmdev_ctx_t ctx = {
	.write_reg = bus_write,
	.read_reg = bus_read,
	.mdelay = bus_delay,
};

static struct gpio_callback irq_cb;
static struct k_work fifo_work;

static struct stream acc = {.id = STREAM_LSM6DSR_ACC, .tag = LSM6DSR_XL_NC_TAG};
static struct stream gyr = {.id = STREAM_LSM6DSR_GYR, .tag = LSM6DSR_GYRO_NC_TAG};

/* active configuration */
static uint8_t enabled;
static uint8_t format;
static uint8_t samples_per_packet;
static uint16_t watermark;
static float acc_scale; /* m/s^2 per LSB */
static float gyr_scale; /* deg/s per LSB */

/* time base, see the file comment */
static struct k_spinlock edge_lock;
static int64_t edge_ticks;
static bool edge_valid;
static bool draining;
static int64_t anchor_ticks;
static int64_t ref_ticks;
static bool has_anchor;
static bool has_ref;
/* sample period in ticks, 16 fractional bits: used until one was measured */
static int64_t nominal_period_q16;
static int8_t freq_fine;

static uint8_t fifo_buf[FIFO_MAX_WORDS * FIFO_WORD_SIZE];

/* --- bus access for the ST register library ------------------------------ */

static int32_t bus_write(void *handle, uint8_t reg, const uint8_t *data, uint16_t len)
{
	const struct spi_buf tx[] = {
		{.buf = &reg, .len = 1},
		{.buf = (uint8_t *)data, .len = len},
	};
	const struct spi_buf_set tx_set = {.buffers = tx, .count = ARRAY_SIZE(tx)};

	return spi_write_dt(&bus, &tx_set);
}

static int32_t bus_read(void *handle, uint8_t reg, uint8_t *data, uint16_t len)
{
	uint8_t addr = reg | 0x80; /* bit 7 marks a read */
	const struct spi_buf tx = {.buf = &addr, .len = 1};
	const struct spi_buf_set tx_set = {.buffers = &tx, .count = 1};
	const struct spi_buf rx[] = {
		{.buf = NULL, .len = 1},
		{.buf = data, .len = len},
	};
	const struct spi_buf_set rx_set = {.buffers = rx, .count = ARRAY_SIZE(rx)};

	return spi_transceive_dt(&bus, &tx_set, &rx_set);
}

static void bus_delay(uint32_t ms)
{
	k_msleep(ms);
}

/* --- time stamps ---------------------------------------------------------- */

static void irq_handler(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	k_spinlock_key_t key = k_spin_lock(&edge_lock);

	/* Only an edge that arrives while the FIFO is not being read marks
	 * the exact moment the watermark was reached. */
	if (!draining) {
		edge_ticks = k_uptime_ticks();
		edge_valid = true;
	}
	k_spin_unlock(&edge_lock, key);

	k_work_submit_to_queue(phyfob_sensor_workq(), &fifo_work);
}

static void timebase_reset(void)
{
	k_spinlock_key_t key = k_spin_lock(&edge_lock);

	edge_valid = false;
	k_spin_unlock(&edge_lock, key);

	has_anchor = false;
	has_ref = false;
	acc.count = gyr.count = 0;
	acc.fill = gyr.fill = 0;
}

/* Uptime ticks at which sample number n of a stream was taken. */
static int64_t sample_ticks(const struct stream *s, uint32_t n)
{
	int32_t offset = (int32_t)(n - s->anchor_n);
	uint32_t span = s->anchor_n - s->ref_n;

	if (has_ref && span > 0 && anchor_ticks > ref_ticks) {
		/* measured period = (anchor_ticks - ref_ticks) / span */
		return anchor_ticks + (int64_t)offset * (anchor_ticks - ref_ticks) / span;
	}
	return anchor_ticks + (((int64_t)offset * nominal_period_q16) >> 16);
}

/* --- FIFO readout --------------------------------------------------------- */

static void emit(struct stream *s, const uint8_t *xyz)
{
	uint32_t n = s->count++;
	uint8_t *pos;

	if (!phyfob_sensor_running()) {
		return;
	}

	if (format == FORMAT_FLOAT) {
		float scale = (s == &acc) ? acc_scale : gyr_scale;

		pos = &s->packet[s->fill * 16];
		pos = phyfob_put_float(pos, app_time_from_ticks(sample_ticks(s, n)));
		for (int axis = 0; axis < 3; axis++) {
			pos = phyfob_put_float(pos, (int16_t)sys_get_le16(&xyz[2 * axis]) * scale);
		}
	} else {
		if (s->fill == 0) {
			/* one time stamp per packet: that of its first sample */
			phyfob_put_float(s->packet, app_time_from_ticks(sample_ticks(s, n)));
		}
		pos = &s->packet[4 + s->fill * 6];
		memcpy(pos, xyz, 6);
		pos += 6;
	}

	if (++s->fill >= samples_per_packet) {
		phyfob_sensor_publish(s->id, s->packet, pos - s->packet);
		s->fill = 0;
	}
}

static int fifo_restart(void)
{
	int err = lsm6dsr_fifo_mode_set(&ctx, LSM6DSR_BYPASS_MODE); /* empties the FIFO */

	timebase_reset();
	if (err == 0 && enabled != 0) {
		err = lsm6dsr_fifo_mode_set(&ctx, LSM6DSR_STREAM_MODE);
	}
	return err;
}

static int fifo_read(uint8_t *buf, uint16_t words)
{
	if (IS_ENABLED(CONFIG_PHYFOB_LSM6DSR_FIFO_BURST)) {
		/* The address wraps around within the seven FIFO output
		 * registers, so one transfer fetches any number of words. */
		return lsm6dsr_read_reg(&ctx, LSM6DSR_FIFO_DATA_OUT_TAG, buf,
					words * FIFO_WORD_SIZE);
	}
	for (uint16_t i = 0; i < words; i++) {
		int err = lsm6dsr_read_reg(&ctx, LSM6DSR_FIFO_DATA_OUT_TAG,
					   &buf[i * FIFO_WORD_SIZE], FIFO_WORD_SIZE);
		if (err != 0) {
			return err;
		}
	}
	return 0;
}

static void fifo_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&edge_lock);
	bool have_edge = edge_valid;
	int64_t t_edge = edge_ticks;

	edge_valid = false;
	draining = true;
	k_spin_unlock(&edge_lock, key);

	/* INT1 stays high as long as the FIFO holds a full packet and only a
	 * rising edge triggers this handler, so read until less is left. */
	while (enabled != 0) {
		uint16_t level = 0;

		if (lsm6dsr_fifo_data_level_get(&ctx, &level) != 0 || level < watermark) {
			break;
		}
		if (level >= FIFO_OVERRUN_LEVEL) {
			LOG_WRN("lsm6dsr: FIFO overrun, restarting");
			(void)fifo_restart();
			break;
		}
		if (fifo_read(fifo_buf, watermark) != 0) {
			break;
		}

		if (have_edge || !has_anchor) {
			/* The newest sample of this batch was taken at the
			 * edge: that fixes sample numbers to time. */
			uint32_t n_acc = 0, n_gyr = 0;

			for (uint16_t i = 0; i < watermark; i++) {
				uint8_t tag = FIFO_TAG(fifo_buf[i * FIFO_WORD_SIZE]);

				n_acc += (tag == acc.tag);
				n_gyr += (tag == gyr.tag);
			}
			anchor_ticks = have_edge ? t_edge : k_uptime_ticks();
			acc.anchor_n = acc.count + n_acc - 1;
			gyr.anchor_n = gyr.count + n_gyr - 1;
			has_anchor = true;
			if (!has_ref && have_edge) {
				ref_ticks = anchor_ticks;
				acc.ref_n = acc.anchor_n;
				gyr.ref_n = gyr.anchor_n;
				has_ref = true;
			}
			have_edge = false;
		}

		for (uint16_t i = 0; i < watermark; i++) {
			const uint8_t *word = &fifo_buf[i * FIFO_WORD_SIZE];
			uint8_t tag = FIFO_TAG(word[0]);

			if (tag == acc.tag) {
				emit(&acc, &word[1]);
			} else if (tag == gyr.tag) {
				emit(&gyr, &word[1]);
			}
		}
	}

	key = k_spin_lock(&edge_lock);
	draining = false;
	k_spin_unlock(&edge_lock, key);
}

/* --- sensor interface ----------------------------------------------------- */

static float acc_lsb_to_ms2(uint8_t range)
{
	/* sensitivity in mg/LSB for 2, 16, 4, 8 g (index = range code) */
	static const float mg_per_lsb[] = {0.061f, 0.488f, 0.122f, 0.244f};

	return mg_per_lsb[range] * 9.81f / 1000.0f;
}

static float gyr_lsb_to_dps(uint8_t range)
{
	switch (range) {
	case LSM6DSR_125dps:
		return 0.004375f;
	case LSM6DSR_250dps:
		return 0.00875f;
	case LSM6DSR_500dps:
		return 0.0175f;
	case LSM6DSR_1000dps:
		return 0.035f;
	case LSM6DSR_2000dps:
		return 0.07f;
	default: /* LSM6DSR_4000dps */
		return 0.14f;
	}
}

static int lsm6dsr_stop(void)
{
	lsm6dsr_int1_ctrl_t int1 = {0};
	int err;

	enabled = 0;
	(void)gpio_pin_interrupt_configure_dt(&irq_gpio, GPIO_INT_DISABLE);

	err = lsm6dsr_xl_data_rate_set(&ctx, LSM6DSR_XL_ODR_OFF);
	err |= lsm6dsr_gy_data_rate_set(&ctx, LSM6DSR_GY_ODR_OFF);
	err |= lsm6dsr_fifo_xl_batch_set(&ctx, LSM6DSR_XL_NOT_BATCHED);
	err |= lsm6dsr_fifo_gy_batch_set(&ctx, LSM6DSR_GY_NOT_BATCHED);
	err |= lsm6dsr_write_reg(&ctx, LSM6DSR_INT1_CTRL, (uint8_t *)&int1, 1);
	err |= fifo_restart();
	return err ? -EIO : 0;
}

static int lsm6dsr_init(void)
{
	uint8_t id = 0;
	uint8_t busy = 1;
	int err;

	k_work_init(&fifo_work, fifo_work_handler);

	if (!spi_is_ready_dt(&bus) || !gpio_is_ready_dt(&irq_gpio)) {
		return -ENODEV;
	}

	(void)lsm6dsr_device_id_get(&ctx, &id);
	if (id != LSM6DSR_ID) {
		LOG_ERR("lsm6dsr: unexpected id 0x%02x", id);
		return -ENODEV;
	}

	(void)lsm6dsr_reset_set(&ctx, PROPERTY_ENABLE);
	for (int i = 0; i < 20 && busy; i++) {
		k_msleep(1);
		(void)lsm6dsr_reset_get(&ctx, &busy);
	}

	(void)lsm6dsr_i3c_disable_set(&ctx, LSM6DSR_I3C_DISABLE);
	(void)lsm6dsr_block_data_update_set(&ctx, PROPERTY_ENABLE);
	(void)lsm6dsr_xl_hp_path_on_out_set(&ctx, LSM6DSR_HP_PATH_DISABLE_ON_OUT);
	(void)lsm6dsr_xl_filter_lp2_set(&ctx, PROPERTY_DISABLE);
	/* Deviation of this chip's oscillator from nominal, for the first
	 * time stamps of a measurement. */
	(void)lsm6dsr_odr_cal_reg_get(&ctx, &freq_fine);

	err = gpio_pin_configure_dt(&irq_gpio, GPIO_INPUT);
	if (err != 0) {
		return err;
	}
	gpio_init_callback(&irq_cb, irq_handler, BIT(irq_gpio.pin));
	err = gpio_add_callback(irq_gpio.port, &irq_cb);
	if (err != 0) {
		return err;
	}
	return lsm6dsr_stop();
}

static int lsm6dsr_validate(const uint8_t *cfg, size_t len)
{
	return lsm6dsr_cfg_validate(cfg, len);
}

static int lsm6dsr_apply_config(const uint8_t *cfg, size_t len)
{
	lsm6dsr_int1_ctrl_t int1 = {.int1_fifo_th = 1};
	uint8_t rate = cfg[CFG_RATE];
	bool acc_on = cfg[CFG_ENABLE] & ENABLE_ACC;
	bool gyr_on = cfg[CFG_ENABLE] & ENABLE_GYR;
	int err = lsm6dsr_stop();

	if (err != 0 || cfg[CFG_ENABLE] == 0) {
		return err;
	}

	format = cfg[CFG_FORMAT];
	samples_per_packet = cfg[CFG_SAMPLES];
	watermark = samples_per_packet * (acc_on + gyr_on);
	acc_scale = acc_lsb_to_ms2(cfg[CFG_RANGE_ACC]);
	gyr_scale = gyr_lsb_to_dps(cfg[CFG_RANGE_GYR]);

	/* ticks per sample = ticks per second / rate, corrected by the trim
	 * value of the chip (0.15 % per step) */
	nominal_period_q16 = ((int64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC << 16) * 1000 / odr_mhz[rate];
	nominal_period_q16 = nominal_period_q16 * 10000 / (10000 + 15 * freq_fine);

	err = lsm6dsr_xl_full_scale_set(&ctx, cfg[CFG_RANGE_ACC]);
	err |= lsm6dsr_gy_full_scale_set(&ctx, cfg[CFG_RANGE_GYR]);
	/* the codes of the batching rates equal those of the output rates */
	err |= lsm6dsr_fifo_xl_batch_set(&ctx, acc_on ? rate : LSM6DSR_XL_NOT_BATCHED);
	err |= lsm6dsr_fifo_gy_batch_set(&ctx, gyr_on ? rate : LSM6DSR_GY_NOT_BATCHED);
	err |= lsm6dsr_fifo_watermark_set(&ctx, watermark);
	err |= lsm6dsr_write_reg(&ctx, LSM6DSR_INT1_CTRL, (uint8_t *)&int1, 1);
	if (err != 0) {
		return -EIO;
	}

	enabled = cfg[CFG_ENABLE];
	err = fifo_restart();
	(void)gpio_pin_interrupt_configure_dt(&irq_gpio, GPIO_INT_EDGE_TO_ACTIVE);
	err |= lsm6dsr_xl_data_rate_set(&ctx, acc_on ? rate : LSM6DSR_XL_ODR_OFF);
	err |= lsm6dsr_gy_data_rate_set(&ctx, gyr_on ? rate : LSM6DSR_GY_ODR_OFF);
	return err ? -EIO : 0;
}

static void lsm6dsr_run_started(void)
{
	/* Drop what was collected before time zero. */
	if (enabled != 0) {
		(void)fifo_restart();
	}
}

static uint16_t lsm6dsr_max_conn_interval_ms(const uint8_t *cfg, size_t len)
{
	uint32_t streams, packets_per_s;

	if (len < CFG_LEN || cfg[CFG_ENABLE] == 0 || cfg[CFG_SAMPLES] == 0 ||
	    cfg[CFG_RATE] > RATE_MAX) {
		return 0;
	}
	streams = ((cfg[CFG_ENABLE] & ENABLE_ACC) != 0) + ((cfg[CFG_ENABLE] & ENABLE_GYR) != 0);
	packets_per_s = odr_mhz[cfg[CFG_RATE]] * streams / cfg[CFG_SAMPLES] / 1000;

	/* A phone accepts about four packets per connection event; plan
	 * with half of that. */
	return (uint16_t)CLAMP(2000U / MAX(packets_per_s, 1U), 7U, 1000U);
}

static const struct phyfob_sensor_ops lsm6dsr_ops = {
	.init = lsm6dsr_init,
	.validate = lsm6dsr_validate,
	.apply_config = lsm6dsr_apply_config,
	.stop = lsm6dsr_stop,
	.run_started = lsm6dsr_run_started,
	.max_conn_interval_ms = lsm6dsr_max_conn_interval_ms,
};

PHYFOB_SENSOR_DEFINE(lsm6dsr, SENSOR_ID_LSM6DSR, 0, &lsm6dsr_ops, 0x00, 0x04, 0x01, 0x0C, 0x00,
		     0x0F, 0x00);
