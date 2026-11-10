/*
 * Unit test of the configuration handling of the sensors, without hardware:
 *  - the four hardware-free validators <name>_cfg_validate(),
 *  - phyfob_sensor_merge_config() of sensor_common.c, with a fake sensor that
 *    registers itself with PHYFOB_SENSOR_DEFINE() and uses the real LSM6DSR
 *    validator.
 *
 * Valid values per field are those of phyfob-interface.yaml.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "sensors/bmp581/bmp581_cfg.h"
#include "sensors/hdc1080/hdc1080_cfg.h"
#include "sensors/lsm6dsr/lsm6dsr_cfg.h"
#include "sensors/sensor_common.h"
#include "sensors/stcc4/stcc4_cfg.h"

#define ACCEPT(call) zassert_equal((call), 0, "expected to be accepted")
#define REJECT(call) zassert_equal((call), -EINVAL, "expected to be rejected")

/* ========================================================================== */
/* LSM6DSR                                                                    */
/* ========================================================================== */

/* the codes of the chip: 250 dps = 0, 4000 = 1, 125 = 2, 500 = 4, 1000 = 8, 2000 = 12 */
static bool gyr_code_valid(unsigned int c)
{
	return c == 0 || c == 1 || c == 2 || c == 4 || c == 8 || c == 12;
}

static int lsm(uint8_t en, uint8_t rate, uint8_t acc, uint8_t gyr, uint8_t fmt, uint8_t samples)
{
	const uint8_t cfg[] = {en, rate, acc, gyr, fmt, samples, 0x00};

	return lsm6dsr_cfg_validate(cfg, sizeof(cfg));
}

ZTEST(sensor_config, test_lsm6dsr_experiment_strings)
{
	const uint8_t a[] = {0x01, 0x06, 0x01, 0x01, 0x00, 0x0F, 0x00};
	const uint8_t b[] = {0x03, 0x04, 0x01, 0x02, 0x00, 0x0F, 0x00};
	const uint8_t c[] = {0x03, 0x05, 0x01, 0x01, 0x00, 0x0F, 0x00};
	const uint8_t d[] = {0x01, 0x0A, 0x01, 0x01, 0x01, 0x28, 0x00};
	/* the default a read returns before the first write */
	const uint8_t def[] = {0x00, 0x04, 0x01, 0x0C, 0x00, 0x0F, 0x00};

	ACCEPT(lsm6dsr_cfg_validate(a, sizeof(a)));
	ACCEPT(lsm6dsr_cfg_validate(b, sizeof(b)));
	ACCEPT(lsm6dsr_cfg_validate(c, sizeof(c)));
	ACCEPT(lsm6dsr_cfg_validate(d, sizeof(d)));
	ACCEPT(lsm6dsr_cfg_validate(def, sizeof(def)));
}

ZTEST(sensor_config, test_lsm6dsr_length)
{
	const uint8_t cfg[] = {0x01, 0x06, 0x01, 0x01, 0x00, 0x0F, 0x00};

	for (size_t len = 0; len < 6; len++) {
		REJECT(lsm6dsr_cfg_validate(cfg, len));
	}
	/* six bytes are enough, the seventh is ignored */
	ACCEPT(lsm6dsr_cfg_validate(cfg, 6));
	ACCEPT(lsm6dsr_cfg_validate(cfg, 7));
	ACCEPT(lsm6dsr_cfg_validate(cfg, 20));
}

ZTEST(sensor_config, test_lsm6dsr_enable)
{
	for (unsigned int v = 0; v < 256; v++) {
		if (v <= 3) {
			ACCEPT(lsm(v, 6, 1, 1, 0, 15));
		} else {
			REJECT(lsm(v, 6, 1, 1, 0, 15));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_rate)
{
	for (unsigned int v = 0; v < 256; v++) {
		if (v >= 1 && v <= 10) {
			ACCEPT(lsm(1, v, 1, 1, 0, 15));
		} else {
			REJECT(lsm(1, v, 1, 1, 0, 15));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_accelerometer_range)
{
	for (unsigned int v = 0; v < 256; v++) {
		if (v <= 3) {
			ACCEPT(lsm(1, 6, v, 1, 0, 15));
		} else {
			REJECT(lsm(1, 6, v, 1, 0, 15));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_gyroscope_range)
{
	for (unsigned int v = 0; v < 256; v++) {
		if (gyr_code_valid(v)) {
			ACCEPT(lsm(2, 6, 1, v, 0, 15));
		} else {
			REJECT(lsm(2, 6, 1, v, 0, 15));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_format)
{
	ACCEPT(lsm(1, 6, 1, 1, 0, 15));
	ACCEPT(lsm(1, 6, 1, 1, 1, 15));
	for (unsigned int v = 2; v < 256; v++) {
		REJECT(lsm(1, 6, 1, 1, v, 15));
	}
}

ZTEST(sensor_config, test_lsm6dsr_samples_float)
{
	REJECT(lsm(1, 6, 1, 1, 0, 0));
	ACCEPT(lsm(1, 6, 1, 1, 0, 1));
	ACCEPT(lsm(1, 6, 1, 1, 0, 15));
	REJECT(lsm(1, 6, 1, 1, 0, 16));
	REJECT(lsm(1, 6, 1, 1, 0, 40));
	for (unsigned int v = 0; v < 256; v++) {
		if (v >= 1 && v <= 15) {
			ACCEPT(lsm(1, 6, 1, 1, 0, v));
		} else {
			REJECT(lsm(1, 6, 1, 1, 0, v));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_samples_int16)
{
	REJECT(lsm(1, 6, 1, 1, 1, 0));
	ACCEPT(lsm(1, 6, 1, 1, 1, 1));
	ACCEPT(lsm(1, 6, 1, 1, 1, 15));
	ACCEPT(lsm(1, 6, 1, 1, 1, 16));
	ACCEPT(lsm(1, 6, 1, 1, 1, 40));
	REJECT(lsm(1, 6, 1, 1, 1, 41));
	for (unsigned int v = 0; v < 256; v++) {
		if (v >= 1 && v <= 40) {
			ACCEPT(lsm(1, 6, 1, 1, 1, v));
		} else {
			REJECT(lsm(1, 6, 1, 1, 1, v));
		}
	}
}

ZTEST(sensor_config, test_lsm6dsr_seventh_byte_is_ignored)
{
	uint8_t cfg[] = {0x01, 0x06, 0x01, 0x01, 0x00, 0x0F, 0x00};

	for (unsigned int v = 0; v < 256; v++) {
		cfg[6] = v;
		ACCEPT(lsm6dsr_cfg_validate(cfg, sizeof(cfg)));
	}
}

/* ========================================================================== */
/* BMP581                                                                     */
/* ========================================================================== */

ZTEST(sensor_config, test_bmp581_experiment_strings)
{
	const uint8_t a[] = {0x01, 0x04, 0x01};
	const uint8_t b[] = {0x01, 0x05, 0x00};
	const uint8_t c[] = {0x01, 0x06, 0x00};
	const uint8_t def[] = {0x00, 0x00, 0x01};

	ACCEPT(bmp581_cfg_validate(a, sizeof(a)));
	ACCEPT(bmp581_cfg_validate(b, sizeof(b)));
	ACCEPT(bmp581_cfg_validate(c, sizeof(c)));
	ACCEPT(bmp581_cfg_validate(def, sizeof(def)));
}

ZTEST(sensor_config, test_bmp581_length_and_enable)
{
	const uint8_t on[] = {0x01, 0x00, 0x00};

	REJECT(bmp581_cfg_validate(on, 0));
	ACCEPT(bmp581_cfg_validate(on, 1));
	ACCEPT(bmp581_cfg_validate(on, 2));
	ACCEPT(bmp581_cfg_validate(on, 3));

	/* enable 0 and 1 only: the legacy RAM logging codes 3 and 4 are gone */
	for (unsigned int v = 0; v < 256; v++) {
		const uint8_t cfg[] = {v, 0x00, 0x00};

		if (v <= 1) {
			ACCEPT(bmp581_cfg_validate(cfg, 1));
			ACCEPT(bmp581_cfg_validate(cfg, 3));
		} else {
			REJECT(bmp581_cfg_validate(cfg, 1));
			REJECT(bmp581_cfg_validate(cfg, 3));
		}
	}
}

ZTEST(sensor_config, test_bmp581_oversampling_and_iir)
{
	for (unsigned int v = 0; v < 256; v++) {
		const uint8_t osr[] = {0x01, v, 0x00};
		const uint8_t iir[] = {0x01, 0x00, v};

		if (v <= 7) {
			ACCEPT(bmp581_cfg_validate(osr, 2));
			ACCEPT(bmp581_cfg_validate(osr, 3));
			ACCEPT(bmp581_cfg_validate(iir, 3));
		} else {
			REJECT(bmp581_cfg_validate(osr, 2));
			REJECT(bmp581_cfg_validate(osr, 3));
			REJECT(bmp581_cfg_validate(iir, 3));
			/* the IIR byte does not exist yet in a 2 byte config */
			ACCEPT(bmp581_cfg_validate(iir, 2));
		}
	}
}

/* ========================================================================== */
/* HDC1080                                                                    */
/* ========================================================================== */

ZTEST(sensor_config, test_hdc1080)
{
	const uint8_t exp[] = {0x01, 0x0A};
	const uint8_t def[] = {0x00, 0x0A};

	ACCEPT(hdc1080_cfg_validate(exp, sizeof(exp)));
	ACCEPT(hdc1080_cfg_validate(def, sizeof(def)));
	REJECT(hdc1080_cfg_validate(exp, 0));
	ACCEPT(hdc1080_cfg_validate(exp, 1));

	for (unsigned int v = 0; v < 256; v++) {
		const uint8_t en[] = {v, 0x0A};
		const uint8_t interval[] = {0x01, v};

		if (v <= 1) {
			ACCEPT(hdc1080_cfg_validate(en, 1));
			ACCEPT(hdc1080_cfg_validate(en, 2));
		} else {
			REJECT(hdc1080_cfg_validate(en, 1));
			REJECT(hdc1080_cfg_validate(en, 2));
		}
		/* every interval is accepted, the module clamps it */
		ACCEPT(hdc1080_cfg_validate(interval, 2));
	}
}

/* ========================================================================== */
/* STCC4                                                                      */
/* ========================================================================== */

ZTEST(sensor_config, test_stcc4)
{
	const uint8_t exp[] = {0x01, 0x0A};
	const uint8_t off[] = {0x00, 0x0A};
	const uint8_t cal[] = {0x02, 0x2A}; /* 420 ppm */

	ACCEPT(stcc4_cfg_validate(exp, sizeof(exp)));
	ACCEPT(stcc4_cfg_validate(off, sizeof(off)));
	ACCEPT(stcc4_cfg_validate(cal, sizeof(cal)));
	REJECT(stcc4_cfg_validate(exp, 0));
	ACCEPT(stcc4_cfg_validate(exp, 1));
	ACCEPT(stcc4_cfg_validate(off, 1));
}

ZTEST(sensor_config, test_stcc4_calibration_needs_a_reference)
{
	const uint8_t zero[] = {0x02, 0x00};
	const uint8_t one[] = {0x02, 0x01};
	const uint8_t max[] = {0x02, 0xFF};

	REJECT(stcc4_cfg_validate(zero, 1)); /* no reference byte at all */
	REJECT(stcc4_cfg_validate(zero, 2)); /* reference 0 */
	ACCEPT(stcc4_cfg_validate(one, 2));
	ACCEPT(stcc4_cfg_validate(max, 2));
}

ZTEST(sensor_config, test_stcc4_enable_values)
{
	for (unsigned int v = 0; v < 256; v++) {
		const uint8_t cfg[] = {v, 0x0A};

		if (v <= 2) {
			ACCEPT(stcc4_cfg_validate(cfg, 2));
		} else {
			REJECT(stcc4_cfg_validate(cfg, 2));
			REJECT(stcc4_cfg_validate(cfg, 1));
		}
	}
	/* the interval byte takes every value when not calibrating */
	for (unsigned int v = 0; v < 256; v++) {
		const uint8_t cfg[] = {0x01, v};

		ACCEPT(stcc4_cfg_validate(cfg, 2));
	}
}

/* ========================================================================== */
/* phyfob_sensor_merge_config() with a fake sensor                            */
/* ========================================================================== */

static int apply_calls;
static uint8_t last_applied[PHYFOB_CFG_MAX_LEN];
static size_t last_applied_len;

static int fake_init(void)
{
	return 0;
}

static int fake_apply(const uint8_t *cfg, size_t len)
{
	apply_calls++;
	last_applied_len = len;
	memcpy(last_applied, cfg, len);
	return 0;
}

static int fake_stop(void)
{
	return 0;
}

static const struct phyfob_sensor_ops fake_ops = {
	.init = fake_init,
	/* the real validator, so that merged configs are really judged */
	.validate = lsm6dsr_cfg_validate,
	.apply_config = fake_apply,
	.stop = fake_stop,
};

static const uint8_t default_cfg[] = {0x00, 0x04, 0x01, 0x0C, 0x00, 0x0F, 0x00};

PHYFOB_SENSOR_DEFINE(fake_imu, SENSOR_ID_LSM6DSR, 0, &fake_ops, 0x00, 0x04, 0x01, 0x0C, 0x00,
		     0x0F, 0x00);

static const struct phyfob_sensor *imu(void)
{
	const struct phyfob_sensor *s = phyfob_sensor_get(SENSOR_ID_LSM6DSR);

	zassert_not_null(s);
	return s;
}

/* Put the current configuration back to the default through the bus, as the
 * GATT layer would. */
static void before(void *fixture)
{
	struct sensor_cfg_msg msg = {.id = SENSOR_ID_LSM6DSR, .len = sizeof(default_cfg)};

	memcpy(msg.raw, default_cfg, sizeof(default_cfg));
	zassert_ok(zbus_chan_pub(&sensor_cfg_chan, &msg, K_MSEC(100)));
	k_sleep(K_MSEC(50)); /* let the sensor work queue apply it */
	apply_calls = 0;
}

ZTEST(sensor_config, test_registry)
{
	zassert_equal_ptr(phyfob_sensor_get(SENSOR_ID_LSM6DSR), &fake_imu_sensor);
	zassert_is_null(phyfob_sensor_get(SENSOR_ID_BMP581));
}

ZTEST(sensor_config, test_merge_single_byte_keeps_the_rest)
{
	struct sensor_cfg_msg out;
	const uint8_t on = 0x01;

	zassert_ok(phyfob_sensor_merge_config(imu(), &on, 1, 0, &out));
	zassert_equal(out.id, SENSOR_ID_LSM6DSR);
	zassert_equal(out.len, 7);
	zassert_equal(out.raw[0], 0x01);
	zassert_mem_equal(&out.raw[1], &default_cfg[1], 6);

	const uint8_t rate = 0x0A;

	zassert_ok(phyfob_sensor_merge_config(imu(), &rate, 1, 1, &out));
	zassert_equal(out.raw[0], 0x00);
	zassert_equal(out.raw[1], 0x0A);
	zassert_mem_equal(&out.raw[2], &default_cfg[2], 5);
}

ZTEST(sensor_config, test_merge_full_write_of_an_experiment)
{
	struct sensor_cfg_msg out;
	const uint8_t exp[] = {0x01, 0x0A, 0x01, 0x01, 0x01, 0x28, 0x00};

	zassert_ok(phyfob_sensor_merge_config(imu(), exp, sizeof(exp), 0, &out));
	zassert_equal(out.len, sizeof(exp));
	zassert_mem_equal(out.raw, exp, sizeof(exp));
}

ZTEST(sensor_config, test_merge_judges_the_merged_result)
{
	struct sensor_cfg_msg out;

	/* 40 samples alone is fine for int16 but not for the default (float) */
	const uint8_t forty = 0x28;

	zassert_equal(phyfob_sensor_merge_config(imu(), &forty, 1, 5, &out), -EINVAL);

	/* writing format and samples together makes it valid */
	const uint8_t both[] = {0x01, 0x28};

	zassert_ok(phyfob_sensor_merge_config(imu(), both, sizeof(both), 4, &out));
	zassert_equal(out.raw[4], 1);
	zassert_equal(out.raw[5], 40);

	/* an invalid rate in a partial write */
	const uint8_t bad_rate = 0x0B;

	zassert_equal(phyfob_sensor_merge_config(imu(), &bad_rate, 1, 1, &out), -EINVAL);
}

ZTEST(sensor_config, test_merge_too_long)
{
	struct sensor_cfg_msg out;
	uint8_t data[PHYFOB_CFG_MAX_LEN + 1] = {0};

	zassert_equal(phyfob_sensor_merge_config(imu(), data, 1, PHYFOB_CFG_MAX_LEN, &out),
		      -EFBIG);
	zassert_equal(phyfob_sensor_merge_config(imu(), data, 2, PHYFOB_CFG_MAX_LEN - 1, &out),
		      -EFBIG);
	zassert_equal(phyfob_sensor_merge_config(imu(), data, PHYFOB_CFG_MAX_LEN + 1, 0, &out),
		      -EFBIG);
}

ZTEST(sensor_config, test_merge_up_to_the_last_byte)
{
	struct sensor_cfg_msg out;
	const uint8_t last = 0x55;

	/* the byte after the end of the configuration, gap filled with zeros */
	zassert_ok(phyfob_sensor_merge_config(imu(), &last, 1, PHYFOB_CFG_MAX_LEN - 1, &out));
	zassert_equal(out.len, PHYFOB_CFG_MAX_LEN);
	zassert_equal(out.raw[PHYFOB_CFG_MAX_LEN - 1], 0x55);
	for (size_t i = sizeof(default_cfg); i < PHYFOB_CFG_MAX_LEN - 1; i++) {
		zassert_equal(out.raw[i], 0, "gap byte %zu", i);
	}

	zassert_ok(phyfob_sensor_merge_config(imu(), &last, 1, 10, &out));
	zassert_equal(out.len, 11);
}

ZTEST(sensor_config, test_merge_does_not_change_the_stored_config)
{
	struct sensor_cfg_msg out;
	uint8_t cur[PHYFOB_CFG_MAX_LEN];
	const uint8_t on = 0x01;

	zassert_ok(phyfob_sensor_merge_config(imu(), &on, 1, 0, &out));
	zassert_equal(phyfob_sensor_get_config(imu(), cur, sizeof(cur)), sizeof(default_cfg));
	zassert_mem_equal(cur, default_cfg, sizeof(default_cfg));
}

ZTEST(sensor_config, test_published_config_becomes_current_and_is_applied)
{
	struct sensor_cfg_msg msg = {.id = SENSOR_ID_LSM6DSR, .len = 7};
	const uint8_t exp[] = {0x03, 0x04, 0x01, 0x02, 0x00, 0x0F, 0x00};
	uint8_t cur[PHYFOB_CFG_MAX_LEN];

	memcpy(msg.raw, exp, sizeof(exp));
	zassert_ok(zbus_chan_pub(&sensor_cfg_chan, &msg, K_MSEC(100)));
	k_sleep(K_MSEC(50));

	zassert_equal(phyfob_sensor_get_config(imu(), cur, sizeof(cur)), sizeof(exp));
	zassert_mem_equal(cur, exp, sizeof(exp));
	zassert_equal(apply_calls, 1);
	zassert_equal(last_applied_len, sizeof(exp));
	zassert_mem_equal(last_applied, exp, sizeof(exp));

	/* a following partial write is merged into the new current config */
	struct sensor_cfg_msg out;
	const uint8_t rate = 0x06;

	zassert_ok(phyfob_sensor_merge_config(imu(), &rate, 1, 1, &out));
	zassert_equal(out.raw[0], 0x03);
	zassert_equal(out.raw[3], 0x02);
}

ZTEST_SUITE(sensor_config, NULL, NULL, before, NULL, NULL);
