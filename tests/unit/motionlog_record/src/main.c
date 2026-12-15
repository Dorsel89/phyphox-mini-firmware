/*
 * Unit test of the flash format of the motion datalogger
 * (app/src/datalog/motionlog_record.c), PIMU version 1 - the same format as
 * firmware 1.2.0.
 *
 * Sector header (48 bytes, little endian):
 *   0 marker u32 "PIMU" | 4 version 1 | 5 sensors | 6 odr | 7 ranges
 *   8 seq u32 | 12 session u16 | 14 rec u16 | 16 clock_s u32
 *   20 clock_frac u16 | 22 flags | 23 freq_fine i8 | 24 period_ns u32
 *   28 crc32 over 0..27 | 32 count u16 + crc8 | 36 utc u32 + crc8
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include "datalog/datalog_record.h"
#include "datalog/motionlog_record.h"

BUILD_ASSERT(MOTION_SECTOR_SIZE == DATALOG_SECTOR_SIZE);
BUILD_ASSERT(MOTION_HEADER_SIZE == 48);
BUILD_ASSERT(MOTION_COUNT_POS + MOTION_COUNT_LEN <= MOTION_UTC_POS);
BUILD_ASSERT(MOTION_UTC_POS + MOTION_UTC_LEN <= MOTION_HEADER_SIZE);

static float get_float(const uint8_t *p)
{
	uint32_t raw = sys_get_le32(p);
	float f;

	memcpy(&f, &raw, sizeof(f));
	return f;
}

static struct motion_sector sec_make(void)
{
	return (struct motion_sector){
		.sensors = MOTION_SENSOR_ALL,
		.odr = 5,
		.range_acc = 1,
		.range_gyr = 0x0C,
		.seq = 0x11223344,
		.session = 7,
		.rec = 3,
		.clock_s = 1000,
		.clock_frac = 32768,
		.flags = MOTION_FLAG_FIRST | MOTION_FLAG_GAP,
		.freq_fine = -5,
		.period_ns = 4587156,
	};
}

ZTEST(motionlog_record, test_sizes)
{
	zassert_equal(motion_sample_size(0), 0);
	zassert_equal(motion_sample_size(MOTION_SENSOR_ACC), 6);
	zassert_equal(motion_sample_size(MOTION_SENSOR_GYR), 6);
	zassert_equal(motion_sample_size(MOTION_SENSOR_ALL), 12);
	/* bits above the two sensors do not count */
	zassert_equal(motion_sample_size(0xFF), 12);

	zassert_equal(motion_samples_per_sector(0), 0);
	zassert_equal(motion_samples_per_sector(MOTION_SENSOR_ALL), 337);
	zassert_equal(motion_samples_per_sector(MOTION_SENSOR_ACC), 674);

	zassert_equal(motion_export_size(MOTION_SENSOR_ALL), 28);
	zassert_equal(motion_export_size(MOTION_SENSOR_GYR), 16);
}

ZTEST(motionlog_record, test_header_layout)
{
	struct motion_sector sec = sec_make();
	uint8_t raw[MOTION_HEADER_SIZE];

	motion_sector_encode(raw, &sec);

	zassert_mem_equal(raw, "PIMU", 4);
	zassert_equal(raw[4], 1);
	zassert_equal(raw[5], MOTION_SENSOR_ALL);
	zassert_equal(raw[6], 5);
	zassert_equal(raw[7], 0xC1);
	zassert_equal(sys_get_le32(&raw[8]), 0x11223344);
	zassert_equal(sys_get_le16(&raw[12]), 7);
	zassert_equal(sys_get_le16(&raw[14]), 3);
	zassert_equal(sys_get_le32(&raw[16]), 1000);
	zassert_equal(sys_get_le16(&raw[20]), 32768);
	zassert_equal(raw[22], MOTION_FLAG_FIRST | MOTION_FLAG_GAP);
	zassert_equal((int8_t)raw[23], -5);
	zassert_equal(sys_get_le32(&raw[24]), 4587156);
	zassert_equal(sys_get_le32(&raw[28]), crc32_ieee(raw, 28));
	/* count and utc stay erased, to be programmed later */
	for (int i = 32; i < MOTION_HEADER_SIZE; i++) {
		zassert_equal(raw[i], 0xFF, "byte %d", i);
	}
}

ZTEST(motionlog_record, test_header_round_trip)
{
	struct motion_sector sec = sec_make();
	struct motion_sector out;
	uint8_t raw[MOTION_HEADER_SIZE];

	motion_sector_encode(raw, &sec);
	memset(&out, 0xA5, sizeof(out));
	zassert_ok(motion_sector_decode(raw, &out));
	zassert_true(motion_is_sector(raw));
	zassert_equal(out.sensors, sec.sensors);
	zassert_equal(out.odr, sec.odr);
	zassert_equal(out.range_acc, sec.range_acc);
	zassert_equal(out.range_gyr, sec.range_gyr);
	zassert_equal(out.seq, sec.seq);
	zassert_equal(out.session, sec.session);
	zassert_equal(out.rec, sec.rec);
	zassert_equal(out.clock_s, sec.clock_s);
	zassert_equal(out.clock_frac, sec.clock_frac);
	zassert_equal(out.flags, sec.flags);
	zassert_equal(out.freq_fine, sec.freq_fine);
	zassert_equal(out.period_ns, sec.period_ns);
}

ZTEST(motionlog_record, test_header_rejected)
{
	struct motion_sector sec = sec_make();
	struct motion_sector out;
	uint8_t raw[MOTION_HEADER_SIZE];
	uint8_t env[DATALOG_SEGMENT_SIZE];
	struct datalog_segment seg = {.seq = 1, .interval_s = 10, .mask = LOG_SENSOR_ALL};

	/* erased flash */
	memset(raw, 0xFF, sizeof(raw));
	zassert_equal(motion_sector_decode(raw, &out), -ENOENT);
	zassert_false(motion_is_sector(raw));

	/* one flipped bit anywhere in the fixed part */
	for (int byte = 0; byte < 32; byte++) {
		motion_sector_encode(raw, &sec);
		raw[byte] ^= 0x10;
		zassert_equal(motion_sector_decode(raw, &out), -ENOENT, "byte %d", byte);
	}

	/* other version */
	motion_sector_encode(raw, &sec);
	raw[4] = 2;
	sys_put_le32(crc32_ieee(raw, 28), &raw[28]);
	zassert_equal(motion_sector_decode(raw, &out), -ENOENT);

	/* the two kinds of sector are never mistaken for each other */
	datalog_segment_encode(env, &seg);
	zassert_false(motion_is_sector(env));
	motion_sector_encode(raw, &sec);
	zassert_false(datalog_slot_is_segment(raw));
	zassert_equal(datalog_segment_decode(raw, &seg), -ENOENT);
}

ZTEST(motionlog_record, test_late_fields)
{
	struct motion_sector sec = sec_make();
	struct motion_sector out;
	uint8_t raw[MOTION_HEADER_SIZE];
	uint16_t count = 0;
	uint32_t utc = 0;

	motion_sector_encode(raw, &sec);
	zassert_equal(motion_count_decode(&raw[MOTION_COUNT_POS], &count), -ENOENT);
	zassert_equal(motion_utc_decode(&raw[MOTION_UTC_POS], &utc), -ENOENT);

	/* programmed into the erased bytes: the fixed part stays valid */
	motion_count_encode(&raw[MOTION_COUNT_POS], 337);
	motion_utc_encode(&raw[MOTION_UTC_POS], 1797292800);
	zassert_ok(motion_sector_decode(raw, &out));
	zassert_ok(motion_count_decode(&raw[MOTION_COUNT_POS], &count));
	zassert_equal(count, 337);
	zassert_ok(motion_utc_decode(&raw[MOTION_UTC_POS], &utc));
	zassert_equal(utc, 1797292800);
	/* the bytes between the fields stay erased */
	zassert_equal(raw[35], 0xFF);
	for (int i = MOTION_UTC_POS + MOTION_UTC_LEN; i < MOTION_HEADER_SIZE; i++) {
		zassert_equal(raw[i], 0xFF, "byte %d", i);
	}

	/* damaged: power lost while programming */
	raw[MOTION_COUNT_POS] ^= 0x01;
	zassert_equal(motion_count_decode(&raw[MOTION_COUNT_POS], &count), -EILSEQ);
	raw[MOTION_UTC_POS + 3] ^= 0x80;
	zassert_equal(motion_utc_decode(&raw[MOTION_UTC_POS], &utc), -EILSEQ);

	/* count 0 is a valid value, not "erased" */
	motion_count_encode(&raw[MOTION_COUNT_POS], 0);
	zassert_ok(motion_count_decode(&raw[MOTION_COUNT_POS], &count));
	zassert_equal(count, 0);
}

ZTEST(motionlog_record, test_time)
{
	struct motion_sector sec = sec_make();

	/* 1000.5 s + n * 4.587156 ms */
	zassert_equal(motion_sample_time_ns(&sec, 0), 1000500000000LL);
	zassert_equal(motion_sample_time_ns(&sec, 336), 1000500000000LL + 336LL * 4587156);

	/* a long running logger clock does not overflow */
	sec.clock_s = 0xFFFFFFFF;
	sec.clock_frac = 0;
	zassert_equal(motion_sample_time_ns(&sec, 1), 4294967295000000000LL + 4587156);
}

ZTEST(motionlog_record, test_set_clock)
{
	const int64_t cases[] = {
		0, 1, 7629, 7630, 15258, 999999999, 1000000000, 1234567890123LL,
		4294967294LL * 1000000000LL + 999992371LL,
	};
	struct motion_sector sec;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		int64_t back;

		motion_set_clock(&sec, cases[i]);
		back = motion_sample_time_ns(&sec, 0);
		/* within half a step of 1/65536 s */
		zassert_true(llabs(back - cases[i]) <= 7630, "case %d: %lld -> %lld", (int)i,
			     (long long)cases[i], (long long)back);
	}

	/* just below a full second carries over */
	motion_set_clock(&sec, 999999999);
	zassert_equal(sec.clock_s, 1);
	zassert_equal(sec.clock_frac, 0);

	/* negative is clamped */
	motion_set_clock(&sec, -5);
	zassert_equal(sec.clock_s, 0);
	zassert_equal(sec.clock_frac, 0);
}

ZTEST(motionlog_record, test_si)
{
	zassert_within(motion_acc_si(16393, 0), 9.81f * 1.0000f, 0.001f);
	zassert_within(motion_acc_si(2049, 1), 9.81f * 0.99991f, 0.001f);
	zassert_within(motion_acc_si(-8197, 2), -9.81f * 1.000034f, 0.001f);
	zassert_within(motion_acc_si(4098, 3), 9.81f * 0.999912f, 0.001f);
	zassert_true(isnan(motion_acc_si(1, 4)));

	zassert_within(motion_gyr_si(1000, 2), 4.375f, 0.0001f);
	zassert_within(motion_gyr_si(1000, 0), 8.75f, 0.0001f);
	zassert_within(motion_gyr_si(1000, 4), 17.5f, 0.0001f);
	zassert_within(motion_gyr_si(1000, 8), 35.0f, 0.0001f);
	zassert_within(motion_gyr_si(-1000, 12), -70.0f, 0.0001f);
	zassert_within(motion_gyr_si(1000, 1), 140.0f, 0.0001f);
	zassert_true(isnan(motion_gyr_si(1, 3)));

	for (int code = 0; code < 16; code++) {
		zassert_equal(motion_acc_range_ok(code), code <= 3, "acc %d", code);
		zassert_equal(motion_gyr_range_ok(code),
			      code == 0 || code == 1 || code == 2 || code == 4 || code == 8 ||
				      code == 12,
			      "gyr %d", code);
	}
}

ZTEST(motionlog_record, test_export)
{
	struct motion_sector sec = sec_make(); /* 16 g, 2000 dps */
	uint8_t raw[12];
	uint8_t out[MOTION_EXPORT_MAX_SIZE];

	sys_put_le16(2049, &raw[0]);
	sys_put_le16((uint16_t)-2049, &raw[2]);
	sys_put_le16(0, &raw[4]);
	sys_put_le16(100, &raw[6]);
	sys_put_le16((uint16_t)-100, &raw[8]);
	sys_put_le16(32767, &raw[10]);

	zassert_equal(motion_sample_export(out, 1.25f, &sec, raw), 28);
	zassert_equal(get_float(&out[0]), 1.25f);
	zassert_within(get_float(&out[4]), 9.81f, 0.01f);
	zassert_within(get_float(&out[8]), -9.81f, 0.01f);
	zassert_equal(get_float(&out[12]), 0.0f);
	zassert_within(get_float(&out[16]), 7.0f, 0.0001f);
	zassert_within(get_float(&out[20]), -7.0f, 0.0001f);
	zassert_within(get_float(&out[24]), 2293.69f, 0.01f);

	/* angular rate only: its values come first in the stored sample */
	sec.sensors = MOTION_SENSOR_GYR;
	zassert_equal(motion_sample_export(out, 0.0f, &sec, raw), 16);
	zassert_within(get_float(&out[4]), 2049 * 0.07f, 0.001f);

	sec.sensors = MOTION_SENSOR_ACC;
	zassert_equal(motion_sample_export(out, 0.0f, &sec, raw), 16);
	zassert_within(get_float(&out[4]), 9.81f, 0.01f);
}

ZTEST(motionlog_record, test_erased_sample)
{
	uint8_t s[12];

	memset(s, 0xFF, sizeof(s));
	zassert_true(motion_sample_is_erased(s, 12));
	s[11] = 0xFE;
	zassert_false(motion_sample_is_erased(s, 12));
	zassert_true(motion_sample_is_erased(s, 6));
}

ZTEST_SUITE(motionlog_record, NULL, NULL, NULL, NULL, NULL);
