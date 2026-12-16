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
 * Two users, one at a time, both on the sensor work queue:
 *  - LIVE: the measurement of a connected phone, configured over cddf1002;
 *    the samples go out as notifications.
 *  - LOG: the motion datalogger (motion_ctrl_chan). Acceleration and angular
 *    rate of one sample time are put together and handed over in blocks
 *    through motion_q; the datalogger writes them to flash. If the queue is
 *    full, the samples wait in the FIFO (512 words, about 1.2 s at 208 Hz
 *    with both sensors) - that bridges the erase of a flash sector.
 *  The common code switches every sensor off when the link drops; that
 *  leaves LOG alone. A new live configuration ends LOG.
 *
 * After switching on, the first samples are dropped: the accelerometer is
 * often off for a sample or two, the gyroscope for about 40 ms
 * (CONFIG_PHYFOB_LSM6DSR_SETTLE_SAMPLES, CONFIG_PHYFOB_LSM6DSR_GYRO_SETTLE_MS).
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
#include "sensors/lsm6dsr/lsm6dsr_fifo.h"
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
#define FIFO_WORD_SIZE  LSM6DSR_FIFO_WORD_SIZE
#define FIFO_TAG(_byte) ((_byte) >> 3)
#define FIFO_MAX_WORDS  (2 * SAMPLES_MAX_INT16)
/* The FIFO holds 512 words. Close to that, samples have been overwritten. */
#define FIFO_OVERRUN_LEVEL 480

#define PACKET_MAX 244

/* A period counts as measured once it spans this many samples. */
#define PERIOD_MIN_SAMPLES 64

/* FIFO_STATUS2: FIFO_OVR_IA (bit 6) and FIFO_OVR_LATCHED (bit 3) */
#define FIFO_STATUS2_OVERRUN 0x48

/* Output data rates in mHz, index = rate code. */
static const uint32_t odr_mhz[RATE_MAX + 1] = {
	0, 12500, 26000, 52000, 104000, 208000, 416000, 833000, 1666000, 3332000, 6667000,
};

enum mode {
	MODE_OFF,
	MODE_LIVE,
	MODE_LOG,
};

struct stream {
	enum data_stream id;
	uint8_t tag;
	/* samples seen since the FIFO was started */
	uint32_t count;
	/* sample count at the newest and at the first usable interrupt */
	uint32_t anchor_n;
	uint32_t ref_n;
	/* samples still to drop after switching on */
	uint16_t settle;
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
static enum mode mode;
static uint8_t enabled;
static uint8_t format;
static uint8_t samples_per_packet;
static uint16_t watermark;
static float acc_scale; /* m/s^2 per LSB */
static float gyr_scale; /* deg/s per LSB */
static bool chip_ok;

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

/* Nominal period of a rate code in ticks (16 fractional bits): ticks per
 * second / rate, corrected by the trim value of the chip (0.15 % per step). */
static int64_t nominal_period(uint8_t rate)
{
	int64_t q16 = ((int64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC << 16) * 1000 / odr_mhz[rate];

	return q16 * 10000 / (10000 + 15 * freq_fine);
}

/* Samples to drop after switching on at this rate. */
static uint16_t settle_samples(uint8_t rate, bool gyro)
{
	uint32_t n = CONFIG_PHYFOB_LSM6DSR_SETTLE_SAMPLES;

	if (gyro) {
		/* samples within the turn-on time, plus the one it ends in */
		n = MAX(n, (uint32_t)((uint64_t)CONFIG_PHYFOB_LSM6DSR_GYRO_SETTLE_MS *
					      odr_mhz[rate] / 1000000U) +
				   1U);
	}
	return (uint16_t)MIN(n, UINT16_MAX);
}

/* --- FIFO ----------------------------------------------------------------- */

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

/* Words in the FIFO, and whether samples were overwritten since the last
 * call (FIFO_STATUS1 and 2 in one transfer; reading clears the latch). */
/* used by the motion logger only */
static __maybe_unused int fifo_status(uint16_t *level, bool *overrun)
{
	uint8_t s[2];

	if (lsm6dsr_read_reg(&ctx, LSM6DSR_FIFO_STATUS1, s, sizeof(s)) != 0) {
		return -EIO;
	}
	*level = s[0] | ((s[1] & 0x03) << 8);
	*overrun = (s[1] & FIFO_STATUS2_OVERRUN) != 0;
	return 0;
}

/* Switch the chip on with the FIFO in stream mode and INT1 at the watermark. */
static int fifo_start(uint8_t en, uint8_t rate, uint8_t range_acc, uint8_t range_gyr,
		      uint16_t wm)
{
	lsm6dsr_int1_ctrl_t int1 = {.int1_fifo_th = 1};
	bool acc_on = en & ENABLE_ACC;
	bool gyr_on = en & ENABLE_GYR;
	int err;

	watermark = wm;
	nominal_period_q16 = nominal_period(rate);
	acc.settle = settle_samples(rate, false);
	gyr.settle = settle_samples(rate, true);

	err = lsm6dsr_xl_full_scale_set(&ctx, range_acc);
	err |= lsm6dsr_gy_full_scale_set(&ctx, range_gyr);
	/* the codes of the batching rates equal those of the output rates */
	err |= lsm6dsr_fifo_xl_batch_set(&ctx, acc_on ? rate : LSM6DSR_XL_NOT_BATCHED);
	err |= lsm6dsr_fifo_gy_batch_set(&ctx, gyr_on ? rate : LSM6DSR_GY_NOT_BATCHED);
	err |= lsm6dsr_fifo_watermark_set(&ctx, watermark);
	err |= lsm6dsr_write_reg(&ctx, LSM6DSR_INT1_CTRL, (uint8_t *)&int1, 1);
	if (err != 0) {
		return -EIO;
	}

	enabled = en;
	err = fifo_restart();
	(void)gpio_pin_interrupt_configure_dt(&irq_gpio, GPIO_INT_EDGE_TO_ACTIVE);
	err |= lsm6dsr_xl_data_rate_set(&ctx, acc_on ? rate : LSM6DSR_XL_ODR_OFF);
	err |= lsm6dsr_gy_data_rate_set(&ctx, gyr_on ? rate : LSM6DSR_GY_ODR_OFF);
	return err ? -EIO : 0;
}

static int hw_stop(void)
{
	lsm6dsr_int1_ctrl_t int1 = {0};
	int err;

	mode = MODE_OFF;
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

/* --- live measurement ----------------------------------------------------- */

static void emit(struct stream *s, const uint8_t *xyz)
{
	uint32_t n = s->count++;
	uint8_t *pos;

	if (s->settle > 0) {
		/* still settling after switching on; counted for the time base */
		s->settle--;
		return;
	}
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

static void live_drain(bool have_edge, int64_t t_edge)
{
	/* INT1 stays high as long as the FIFO holds a full packet and only a
	 * rising edge triggers this handler, so read until less is left. */
	while (mode == MODE_LIVE) {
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
}

/* --- motion logger -------------------------------------------------------- */

#if defined(CONFIG_PHYFOB_MOTIONLOG)

BUILD_ASSERT(CONFIG_PHYFOB_MOTIONLOG_BLOCK_SIZE % 12 == 0,
	     "a block must hold whole samples of both sensors");

/* A full block waits this long for room in the queue at the end of a
 * recording; otherwise the FIFO keeps the samples until there is room. */
#define LOG_FINAL_WAIT  K_SECONDS(1)
#define LOG_RETRY_DELAY K_MSEC(20)

static void retry_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(retry_work, retry_work_handler);

static void ctrl_work_handler(struct k_work *work);
static K_WORK_DEFINE(ctrl_work, ctrl_work_handler);

static struct k_spinlock ctrl_lock;
static struct motion_ctrl_msg ctrl_pending;

static struct {
	uint8_t gen;
	uint8_t sensors;
	uint8_t nsens;
	uint8_t per_block;
	/* FIFO words read since the FIFO was started */
	uint32_t words;
	/* Sample numbers (sample times, both sensors together) of the newest
	 * edge and of the first one, for the time base. */
	uint32_t anchor_n;
	uint32_t ref_n;
	/* sample times still to drop after switching on */
	uint16_t settle;
	/* samples were lost before the next block */
	bool gap;
	/* the period was measured before an overrun and carried over */
	bool period_carried;
	struct lsm6dsr_fifo_asm fasm;
	struct motion_block block;
} lg;

/* Anchor the sample numbers of the recording to the time of an edge: the
 * word that reached the watermark was taken then. Nothing was read since,
 * so it is the watermark-th word after those read already. */
static void log_anchor(int64_t ticks, uint32_t newest_word)
{
	anchor_ticks = ticks;
	lg.anchor_n = newest_word / lg.nsens;
	has_anchor = true;
	if (!has_ref) {
		ref_ticks = ticks;
		lg.ref_n = lg.anchor_n;
		has_ref = true;
	}
}

static uint32_t period_ns_now(bool *measured)
{
	uint32_t span = lg.anchor_n - lg.ref_n;

	if (has_ref && span >= PERIOD_MIN_SAMPLES && anchor_ticks > ref_ticks) {
		*measured = true;
		return (uint32_t)((anchor_ticks - ref_ticks) * NSEC_PER_SEC /
				  CONFIG_SYS_CLOCK_TICKS_PER_SEC / span);
	}
	*measured = lg.period_carried;
	return (uint32_t)((nominal_period_q16 * NSEC_PER_SEC / CONFIG_SYS_CLOCK_TICKS_PER_SEC) >>
			  16);
}

/* Put the block into the queue. It gets the time base as known now. */
static int log_push(k_timeout_t wait)
{
	struct motion_block *b = &lg.block;
	bool measured;
	int err;

	b->period_ns = period_ns_now(&measured);
	if (measured) {
		b->flags |= MOTION_BLOCK_MEASURED;
	}
	b->t_first_ns = k_ticks_to_ns_near64(anchor_ticks) +
			((int64_t)b->first - (int64_t)lg.anchor_n) * b->period_ns;
	b->gen = lg.gen;
	b->freq_fine = freq_fine;

	err = k_msgq_put(&motion_q, b, wait);
	if (err != 0) {
		/* only at the end of a recording, when the datalogger is stuck */
		LOG_WRN("lsm6dsr: motion block dropped");
		lg.gap = true;
	}
	b->n = 0;
	b->flags = 0;
	return err;
}

static void log_sample(uint32_t p, const uint8_t *data)
{
	struct motion_block *b = &lg.block;
	size_t size = 6 * lg.nsens;

	if (lg.settle > 0) {
		lg.settle--;
		return;
	}
	if (b->n > 0 && p != b->first + b->n) {
		/* a sample time is missing: its time would be wrong */
		(void)log_push(K_NO_WAIT);
		lg.gap = true;
	}
	if (b->n == 0) {
		b->first = p;
		if (lg.gap) {
			b->flags |= MOTION_BLOCK_GAP;
			lg.gap = false;
		}
	}
	memcpy(&b->data[b->n * size], data, size);
	b->n++;
}

/* Samples were overwritten in the FIFO. What is left is thrown away too
 * (it cannot be placed in time), and the FIFO starts afresh; the period
 * measured so far stays. */
static void log_overrun(void)
{
	bool measured;
	uint32_t period_ns = period_ns_now(&measured);

	LOG_WRN("lsm6dsr: FIFO overrun in log mode");
	if (lg.block.n > 0) {
		(void)log_push(K_NO_WAIT);
	}
	if (measured) {
		nominal_period_q16 = ((int64_t)period_ns * CONFIG_SYS_CLOCK_TICKS_PER_SEC << 16) /
				     NSEC_PER_SEC;
		lg.period_carried = true;
	}
	(void)fifo_restart();
	lg.words = 0;
	lsm6dsr_fifo_asm_init(&lg.fasm, lg.sensors);
	lg.gap = true;
}

/*
 * Read the FIFO into blocks. Not final: as long as the FIFO holds a
 * watermark (the next edge brings the rest) and there is room in the
 * queue (otherwise try again shortly; INT1 stays high and gives no new
 * edge). Final: everything, then the END block.
 */
static void log_drain(bool have_edge, int64_t t_edge, bool final)
{
	if (have_edge) {
		log_anchor(t_edge, lg.words + watermark - 1);
	}

	for (int round = 0; round < 64; round++) {
		uint16_t level;
		bool overrun;
		uint16_t words;

		if (fifo_status(&level, &overrun) != 0) {
			break;
		}
		if (overrun) {
			log_overrun();
			break;
		}
		if (level == 0 || (!final && level < watermark)) {
			break;
		}
		if (!has_anchor) {
			/* no edge yet: the newest word is about now */
			log_anchor(k_uptime_ticks(), lg.words + level - 1);
		}

		if (lg.block.n >= lg.per_block) {
			/* No room: the samples wait in the FIFO, not in a dropped
			 * block. The only producer, so the room stays. */
			if (!final && k_msgq_num_free_get(&motion_q) == 0) {
				(void)k_work_reschedule_for_queue(phyfob_sensor_workq(),
								  &retry_work, LOG_RETRY_DELAY);
				break;
			}
			(void)log_push(final ? LOG_FINAL_WAIT : K_NO_WAIT);
		}

		/* never more samples than fit into the block */
		words = MIN(level, (uint16_t)((lg.per_block - lg.block.n) * lg.nsens));
		words = MIN(words, FIFO_MAX_WORDS);
		if (fifo_read(fifo_buf, words) != 0) {
			break;
		}
		for (uint16_t i = 0; i < words; i++) {
			if (lsm6dsr_fifo_asm_word(&lg.fasm, &fifo_buf[i * FIFO_WORD_SIZE])) {
				log_sample((lg.words + i) / lg.nsens, lg.fasm.buf);
			}
		}
		lg.words += words;
	}

	if (final) {
		lg.block.flags |= MOTION_BLOCK_END;
		(void)log_push(LOG_FINAL_WAIT);
	}
}

static void retry_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	k_work_submit_to_queue(phyfob_sensor_workq(), &fifo_work);
}

/* End a recording: read what is left, send the END block, switch off. */
static void log_finish(void)
{
	if (mode != MODE_LOG) {
		return;
	}
	(void)k_work_cancel_delayable(&retry_work);
	log_drain(false, 0, true);
	(void)hw_stop();
}

static void log_begin(const struct motion_ctrl_msg *msg)
{
	uint8_t sensors = msg->sensors & (ENABLE_ACC | ENABLE_GYR);
	int err;

	memset(&lg, 0, sizeof(lg));
	lg.gen = msg->gen;
	lg.sensors = sensors;
	lg.nsens = ((sensors & ENABLE_ACC) != 0) + ((sensors & ENABLE_GYR) != 0);
	lsm6dsr_fifo_asm_init(&lg.fasm, sensors);

	if (!chip_ok || lg.nsens == 0 || msg->odr < RATE_MIN || msg->odr > 5) {
		/* nothing to record: tell the datalogger right away */
		lg.nsens = MAX(lg.nsens, 1);
		lg.block.flags = MOTION_BLOCK_END;
		(void)log_push(K_NO_WAIT);
		return;
	}
	lg.per_block = CONFIG_PHYFOB_MOTIONLOG_BLOCK_SIZE / (6 * lg.nsens);

	err = fifo_start(sensors, msg->odr, msg->range_acc, msg->range_gyr,
			 CONFIG_PHYFOB_MOTIONLOG_WATERMARK);
	/* a sample time is complete once its slowest sensor has settled */
	lg.settle = MAX((sensors & ENABLE_ACC) ? acc.settle : 0,
			(sensors & ENABLE_GYR) ? gyr.settle : 0);
	if (err != 0) {
		LOG_ERR("lsm6dsr: log start failed (%d)", err);
		(void)hw_stop();
		lg.block.flags = MOTION_BLOCK_END;
		(void)log_push(K_NO_WAIT);
		return;
	}
	mode = MODE_LOG;
}

static void ctrl_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&ctrl_lock);
	struct motion_ctrl_msg msg = ctrl_pending;

	k_spin_unlock(&ctrl_lock, key);
	ARG_UNUSED(work);

	/* whatever the sensor did, it ends here */
	log_finish();
	if (msg.start) {
		if (mode != MODE_OFF) {
			(void)hw_stop();
		}
		log_begin(&msg);
	}
}

static void motion_ctrl_cb(const struct zbus_channel *chan)
{
	const struct motion_ctrl_msg *msg = zbus_chan_const_msg(chan);
	k_spinlock_key_t key = k_spin_lock(&ctrl_lock);

	ctrl_pending = *msg;
	k_spin_unlock(&ctrl_lock, key);
	k_work_submit_to_queue(phyfob_sensor_workq(), &ctrl_work);
}

ZBUS_LISTENER_DEFINE(lsm6dsr_motion_lis, motion_ctrl_cb);
ZBUS_CHAN_ADD_OBS(motion_ctrl_chan, lsm6dsr_motion_lis, 0);

#else /* !CONFIG_PHYFOB_MOTIONLOG */

static void log_drain(bool have_edge, int64_t t_edge, bool final)
{
	ARG_UNUSED(have_edge);
	ARG_UNUSED(t_edge);
	ARG_UNUSED(final);
}

static void log_finish(void)
{
}

#endif /* CONFIG_PHYFOB_MOTIONLOG */

/* --- FIFO readout --------------------------------------------------------- */

static void fifo_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&edge_lock);
	bool have_edge = edge_valid;
	int64_t t_edge = edge_ticks;

	edge_valid = false;
	draining = true;
	k_spin_unlock(&edge_lock, key);
	ARG_UNUSED(work);

	if (mode == MODE_LIVE) {
		live_drain(have_edge, t_edge);
	} else if (mode == MODE_LOG) {
		log_drain(have_edge, t_edge, false);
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
	/* The link dropped. A motion recording that runs now owns the
	 * sensor; it is ended by its own stop (motion_ctrl_chan). */
	if (mode == MODE_LOG) {
		return 0;
	}
	return hw_stop();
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
	err = hw_stop();
	chip_ok = (err == 0);
	return err;
}

static int lsm6dsr_validate(const uint8_t *cfg, size_t len)
{
	return lsm6dsr_cfg_validate(cfg, len);
}

static int lsm6dsr_apply_config(const uint8_t *cfg, size_t len)
{
	bool acc_on = cfg[CFG_ENABLE] & ENABLE_ACC;
	bool gyr_on = cfg[CFG_ENABLE] & ENABLE_GYR;
	int err;

	/* A live configuration ends a motion recording (normally the
	 * datalogger has ended it already, when the phone connected). */
	log_finish();
	err = hw_stop();
	if (err != 0 || cfg[CFG_ENABLE] == 0) {
		return err;
	}

	format = cfg[CFG_FORMAT];
	samples_per_packet = cfg[CFG_SAMPLES];
	acc_scale = acc_lsb_to_ms2(cfg[CFG_RANGE_ACC]);
	gyr_scale = gyr_lsb_to_dps(cfg[CFG_RANGE_GYR]);

	err = fifo_start(cfg[CFG_ENABLE], cfg[CFG_RATE], cfg[CFG_RANGE_ACC], cfg[CFG_RANGE_GYR],
			 samples_per_packet * (acc_on + gyr_on));
	if (err != 0) {
		(void)hw_stop();
		return err;
	}
	mode = MODE_LIVE;
	return 0;
}

static void lsm6dsr_run_started(void)
{
	/* Drop what was collected before time zero. */
	if (mode == MODE_LIVE) {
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
