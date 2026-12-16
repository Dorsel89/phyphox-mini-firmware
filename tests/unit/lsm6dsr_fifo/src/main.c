/*
 * Unit test of putting LSM6DSR FIFO words together to samples
 * (app/src/sensors/lsm6dsr/lsm6dsr_fifo.c).
 *
 * FIFO word: tag byte (bits 7..3 sensor tag: 1 gyroscope, 2 accelerometer;
 * bits 2..1 tag counter; bit 0 parity), then x, y, z int16 little endian.
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "sensors/lsm6dsr/lsm6dsr_fifo.h"

#define TAG_TIMESTAMP 0x04

static void make_word(uint8_t *w, uint8_t tag, uint8_t cnt, int16_t x, int16_t y, int16_t z)
{
	w[0] = (uint8_t)((tag << 3) | ((cnt & 0x03) << 1));
	sys_put_le16((uint16_t)x, &w[1]);
	sys_put_le16((uint16_t)y, &w[3]);
	sys_put_le16((uint16_t)z, &w[5]);
}

static int16_t get_i16(const uint8_t *p)
{
	return (int16_t)sys_get_le16(p);
}

static bool feed(struct lsm6dsr_fifo_asm *a, uint8_t tag, uint8_t cnt, int16_t v)
{
	uint8_t w[LSM6DSR_FIFO_WORD_SIZE];

	make_word(w, tag, cnt, v, (int16_t)(v + 1), (int16_t)(v + 2));
	return lsm6dsr_fifo_asm_word(a, w);
}

ZTEST(lsm6dsr_fifo, test_acc_only)
{
	struct lsm6dsr_fifo_asm a;

	lsm6dsr_fifo_asm_init(&a, LSM6DSR_FIFO_ACC);
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_ACC, 0, 100));
	zassert_equal(get_i16(&a.buf[0]), 100);
	zassert_equal(get_i16(&a.buf[2]), 101);
	zassert_equal(get_i16(&a.buf[4]), 102);
	/* every word is a sample, also with the same tag counter */
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_ACC, 0, -5));
	zassert_equal(get_i16(&a.buf[0]), -5);
	/* words of a sensor that is not recorded are ignored */
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 1, 7));
	zassert_false(feed(&a, TAG_TIMESTAMP, 1, 7));
}

ZTEST(lsm6dsr_fifo, test_gyro_only)
{
	struct lsm6dsr_fifo_asm a;

	lsm6dsr_fifo_asm_init(&a, LSM6DSR_FIFO_GYR);
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 0, 1));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 0, 300));
	/* alone, the angular rate starts at byte 0 */
	zassert_equal(get_i16(&a.buf[0]), 300);
	zassert_equal(get_i16(&a.buf[4]), 302);
}

ZTEST(lsm6dsr_fifo, test_both_any_order)
{
	struct lsm6dsr_fifo_asm a;

	lsm6dsr_fifo_asm_init(&a, LSM6DSR_FIFO_ACC | LSM6DSR_FIFO_GYR);

	/* acceleration first */
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 1, 10));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 1, 20));
	zassert_equal(get_i16(&a.buf[0]), 10);
	zassert_equal(get_i16(&a.buf[6]), 20);
	zassert_equal(get_i16(&a.buf[10]), 22);

	/* angular rate first: the sample has the same layout */
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 2, 40));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_ACC, 2, 30));
	zassert_equal(get_i16(&a.buf[0]), 30);
	zassert_equal(get_i16(&a.buf[6]), 40);
}

ZTEST(lsm6dsr_fifo, test_lost_word)
{
	struct lsm6dsr_fifo_asm a;

	lsm6dsr_fifo_asm_init(&a, LSM6DSR_FIFO_ACC | LSM6DSR_FIFO_GYR);

	/* the angular rate of sample time 0 is missing: the word of time 1
	 * starts a new sample, the half one is dropped */
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 0, 1));
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 1, 2));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 1, 3));
	zassert_equal(get_i16(&a.buf[0]), 2);
	zassert_equal(get_i16(&a.buf[6]), 3);

	/* a second word of the same sensor with the same counter (the counter
	 * went round): also a new sample */
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 2, 4));
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 2, 5));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_ACC, 2, 6));
	zassert_equal(get_i16(&a.buf[0]), 6);
	zassert_equal(get_i16(&a.buf[6]), 5);
}

ZTEST(lsm6dsr_fifo, test_other_words_between)
{
	struct lsm6dsr_fifo_asm a;

	lsm6dsr_fifo_asm_init(&a, LSM6DSR_FIFO_ACC | LSM6DSR_FIFO_GYR);
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 3, 8));
	/* a timestamp word does not break the sample */
	zassert_false(feed(&a, TAG_TIMESTAMP, 0, 0));
	zassert_true(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 3, 9));
	zassert_equal(get_i16(&a.buf[0]), 8);
	zassert_equal(get_i16(&a.buf[6]), 9);
}

ZTEST(lsm6dsr_fifo, test_init_masks)
{
	struct lsm6dsr_fifo_asm a;

	memset(&a, 0xA5, sizeof(a));
	lsm6dsr_fifo_asm_init(&a, 0xFF);
	zassert_equal(a.sensors, LSM6DSR_FIFO_ACC | LSM6DSR_FIFO_GYR);
	zassert_equal(a.have, 0);

	/* no sensor: never a sample */
	lsm6dsr_fifo_asm_init(&a, 0);
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_ACC, 0, 1));
	zassert_false(feed(&a, LSM6DSR_FIFO_TAG_GYRO, 0, 1));
}

ZTEST_SUITE(lsm6dsr_fifo, NULL, NULL, NULL, NULL, NULL);
