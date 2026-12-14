/*
 * Unit test of the flash formats of the datalogger
 * (app/src/datalog/datalog_record.c), datalog format 2.
 *
 * Record (10 bytes, little endian):
 *   0 pressure u24 0.1 Pa | 3 co2 u16 ppm | 5 temp i16 0.01 degC
 *   7 humidity u16 0.01 %RH | 9 crc8
 *   not available: 0xFFFFFF (pressure), 0xFFFF (co2, humidity), 0x8000 (temp)
 * Segment header (30 bytes = 3 slots):
 *   0 marker u24 0xFFFFFE | 3 version 2 | 4 seq u32 | 8 session u16
 *   10 interval u16 | 12 mask u8 | 13 flags u8 (bit 0 utc valid)
 *   14 clock u32 | 18 utc u32 | 22..25 0xFF | 26 crc32 over bytes 0..25
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include "datalog/datalog_record.h"

static struct phyfob_sample sample(float co2, float t, float rh, float p)
{
	return (struct phyfob_sample){.co2_ppm = co2, .temperature_c = t, .humidity_rh = rh,
				      .pressure_hpa = p};
}

BUILD_ASSERT(DATALOG_SLOT_SIZE == 10);
BUILD_ASSERT(DATALOG_SLOTS_PER_SECTOR == 409);
BUILD_ASSERT(DATALOG_SEGMENT_SLOTS == 3);
BUILD_ASSERT(DATALOG_SEGMENT_SIZE == 30);
BUILD_ASSERT(DATALOG_RECORDS_PER_SECTOR == 406);

ZTEST(datalog_record, test_constants)
{
	zassert_equal(DATALOG_SLOT_SIZE, 10);
	zassert_equal(DATALOG_SLOTS_PER_SECTOR, 409);
	zassert_equal(DATALOG_SEGMENT_SLOTS, 3);
	zassert_equal(DATALOG_SEGMENT_SIZE, 30);
	zassert_equal(DATALOG_RECORDS_PER_SECTOR, 406);
	zassert_true(DATALOG_SLOTS_PER_SECTOR * DATALOG_SLOT_SIZE <= DATALOG_SECTOR_SIZE);
}

/* --- segment header ------------------------------------------------------- */

static struct datalog_segment seg_make(uint32_t seq, uint16_t session, uint16_t interval,
				       uint8_t mask, bool utc_valid, uint32_t clock, uint32_t utc)
{
	return (struct datalog_segment){.seq = seq, .session = session, .interval_s = interval,
					.mask = mask, .utc_valid = utc_valid, .clock_s = clock,
					.utc_s = utc};
}

ZTEST(datalog_record, test_segment_round_trip)
{
	const struct datalog_segment cases[] = {
		seg_make(0, 0, 0, 0, false, 0, 0),
		seg_make(1, 1, 10, LOG_SENSOR_ALL, true, 100, 1794398400),
		seg_make(0x11223344, 0xFFFF, 65535, LOG_SENSOR_CO2, true, 0xFFFFFFFF, 0xFFFFFFFF),
		seg_make(0xFFFFFFFF, 0, 1, LOG_SENSOR_TEMPERATURE | LOG_SENSOR_PRESSURE, false,
			 12345, 0),
		seg_make(0xFFFFFFFF, 0xFFFF, 3600, LOG_SENSOR_HUMIDITY, true, 0, 1),
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		uint8_t buf[DATALOG_SEGMENT_SIZE];
		struct datalog_segment out;

		memset(&out, 0xA5, sizeof(out));
		datalog_segment_encode(buf, &cases[i]);
		zassert_ok(datalog_segment_decode(buf, &out), "case %d", (int)i);
		zassert_equal(out.seq, cases[i].seq, "case %d", (int)i);
		zassert_equal(out.session, cases[i].session, "case %d", (int)i);
		zassert_equal(out.interval_s, cases[i].interval_s, "case %d", (int)i);
		zassert_equal(out.mask, cases[i].mask, "case %d", (int)i);
		zassert_equal(out.utc_valid, cases[i].utc_valid, "case %d", (int)i);
		zassert_equal(out.clock_s, cases[i].clock_s, "case %d", (int)i);
		zassert_equal(out.utc_s, cases[i].utc_s, "case %d", (int)i);
	}
}

ZTEST(datalog_record, test_segment_layout)
{
	const struct datalog_segment seg = seg_make(0x11223344, 0x5566, 0x0708,
						    LOG_SENSOR_CO2 | LOG_SENSOR_PRESSURE, true,
						    0x01020304, 0xAABBCCDD);
	uint8_t buf[DATALOG_SEGMENT_SIZE];

	datalog_segment_encode(buf, &seg);

	/* marker 0xFFFFFE little endian */
	zassert_equal(buf[0], 0xFE);
	zassert_equal(buf[1], 0xFF);
	zassert_equal(buf[2], 0xFF);
	zassert_equal(buf[3], 2, "version");
	zassert_equal(sys_get_le32(&buf[4]), 0x11223344);
	zassert_equal(buf[4], 0x44);
	zassert_equal(sys_get_le16(&buf[8]), 0x5566);
	zassert_equal(buf[8], 0x66);
	zassert_equal(sys_get_le16(&buf[10]), 0x0708);
	zassert_equal(buf[10], 0x08);
	zassert_equal(buf[12], LOG_SENSOR_CO2 | LOG_SENSOR_PRESSURE);
	zassert_equal(buf[13], 0x01, "flags: utc valid");
	zassert_equal(sys_get_le32(&buf[14]), 0x01020304);
	zassert_equal(buf[14], 0x04);
	zassert_equal(sys_get_le32(&buf[18]), 0xAABBCCDD);
	zassert_equal(buf[18], 0xDD);
	for (int i = 22; i < 26; i++) {
		zassert_equal(buf[i], 0xFF, "padding %d", i);
	}
	/* CRC32 over the first 26 bytes */
	zassert_equal(sys_get_le32(&buf[26]), crc32_ieee(buf, 26));
}

ZTEST(datalog_record, test_segment_utc_zero_when_not_valid)
{
	const struct datalog_segment seg = seg_make(5, 2, 10, LOG_SENSOR_ALL, false, 77,
						    0x12345678);
	uint8_t buf[DATALOG_SEGMENT_SIZE];
	struct datalog_segment out;

	datalog_segment_encode(buf, &seg);
	zassert_equal(buf[13], 0x00);
	zassert_equal(sys_get_le32(&buf[18]), 0);

	zassert_ok(datalog_segment_decode(buf, &out));
	zassert_false(out.utc_valid);
	zassert_equal(out.utc_s, 0);
	zassert_equal(out.clock_s, 77);
}

ZTEST(datalog_record, test_segment_rejects_damage)
{
	const struct datalog_segment seg = seg_make(42, 3, 10, LOG_SENSOR_ALL, true, 1000,
						    1794398400);
	uint8_t buf[DATALOG_SEGMENT_SIZE];
	uint8_t bad[DATALOG_SEGMENT_SIZE];
	struct datalog_segment out;

	datalog_segment_encode(buf, &seg);

	/* any single flipped bit: wrong marker, version or CRC */
	for (int bit = 0; bit < DATALOG_SEGMENT_SIZE * 8; bit++) {
		memcpy(bad, buf, sizeof(bad));
		bad[bit / 8] ^= BIT(bit % 8);
		zassert_equal(datalog_segment_decode(bad, &out), -ENOENT, "bit %d", bit);
	}

	/* unknown version with a matching CRC */
	memcpy(bad, buf, sizeof(bad));
	bad[3] = 1;
	sys_put_le32(crc32_ieee(bad, 26), &bad[26]);
	zassert_equal(datalog_segment_decode(bad, &out), -ENOENT);
	bad[3] = 3;
	sys_put_le32(crc32_ieee(bad, 26), &bad[26]);
	zassert_equal(datalog_segment_decode(bad, &out), -ENOENT);

	/* sanity: the same manipulation with the right version is accepted */
	bad[3] = 2;
	sys_put_le32(crc32_ieee(bad, 26), &bad[26]);
	zassert_ok(datalog_segment_decode(bad, &out));
}

ZTEST(datalog_record, test_segment_rejects_erased_and_zero)
{
	uint8_t buf[DATALOG_SEGMENT_SIZE];
	struct datalog_segment out;

	memset(buf, 0xFF, sizeof(buf));
	zassert_equal(datalog_segment_decode(buf, &out), -ENOENT);
	memset(buf, 0x00, sizeof(buf));
	zassert_equal(datalog_segment_decode(buf, &out), -ENOENT);
}

ZTEST(datalog_record, test_slot_is_segment)
{
	const struct datalog_segment seg = seg_make(1, 1, 10, LOG_SENSOR_ALL, false, 0, 0);
	uint8_t buf[DATALOG_SEGMENT_SIZE];
	uint8_t slot[DATALOG_SLOT_SIZE];

	datalog_segment_encode(buf, &seg);
	zassert_true(datalog_slot_is_segment(buf));

	memset(slot, 0xFF, sizeof(slot));
	zassert_false(datalog_slot_is_segment(slot));
	memset(slot, 0x00, sizeof(slot));
	zassert_false(datalog_slot_is_segment(slot));

	/* only the marker counts, not the rest of the slot */
	memset(slot, 0x00, sizeof(slot));
	slot[0] = 0xFE;
	slot[1] = 0xFF;
	slot[2] = 0xFF;
	zassert_true(datalog_slot_is_segment(slot));
	slot[0] = 0xFF; /* 0xFFFFFF is "pressure not available", not a marker */
	zassert_false(datalog_slot_is_segment(slot));
}

/* --- record --------------------------------------------------------------- */

ZTEST(datalog_record, test_record_round_trip_all_values)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample in = sample(800.0f, 23.45f, 55.5f, 1013.25f);
	struct phyfob_sample out;

	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_ALL, &in), LOG_SENSOR_ALL);

	/* stored with the documented scaling; 1013250 = 0x0F7602 */
	zassert_equal(sys_get_le24(&rec[0]), 1013250); /* 0.1 Pa */
	zassert_equal(rec[0], 0x02);
	zassert_equal(rec[1], 0x76);
	zassert_equal(rec[2], 0x0F);
	zassert_equal(sys_get_le16(&rec[3]), 800);     /* 1 ppm */
	zassert_equal((int16_t)sys_get_le16(&rec[5]), 2345); /* 0.01 degC */
	zassert_equal(sys_get_le16(&rec[7]), 5550);    /* 0.01 %RH */

	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.co2_ppm, 800.0f, 0.5f);
	zassert_within(out.temperature_c, 23.45f, 0.005f);
	zassert_within(out.humidity_rh, 55.5f, 0.005f);
	zassert_within(out.pressure_hpa, 1013.25f, 0.001f);
}

ZTEST(datalog_record, test_record_negative_temperature)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample in = sample(NAN, -5.25f, NAN, NAN);
	struct phyfob_sample out;

	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_TEMPERATURE, &in),
		      LOG_SENSOR_TEMPERATURE);

	/* -525 = 0xFDF3 in two's complement */
	zassert_equal(rec[5], 0xF3);
	zassert_equal(rec[6], 0xFD);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.temperature_c, -5.25f, 0.005f);

	in = sample(NAN, -40.0f, NAN, NAN);
	datalog_record_encode(rec, LOG_SENSOR_TEMPERATURE, &in);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.temperature_c, -40.0f, 0.005f);
}

ZTEST(datalog_record, test_nan_and_not_requested_values)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;

	/* NAN in a requested value: not in the returned mask, sentinel, NAN on decode */
	struct phyfob_sample in = sample(NAN, 21.0f, NAN, 1000.0f);

	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_ALL, &in),
		      LOG_SENSOR_TEMPERATURE | LOG_SENSOR_PRESSURE);
	zassert_equal(sys_get_le16(&rec[3]), 0xFFFF);
	zassert_equal(sys_get_le16(&rec[7]), 0xFFFF);
	zassert_equal(sys_get_le24(&rec[0]), 1000000); /* 1000 hPa */
	zassert_equal((int16_t)sys_get_le16(&rec[5]), 2100);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_true(isnan(out.co2_ppm));
	zassert_true(isnan(out.humidity_rh));
	zassert_within(out.temperature_c, 21.0f, 0.005f);
	zassert_within(out.pressure_hpa, 1000.0f, 0.001f);

	/* a value that was not requested is not stored, even if it is a number */
	in = sample(500.0f, 21.0f, 40.0f, 1000.0f);
	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_CO2 | LOG_SENSOR_HUMIDITY, &in),
		      LOG_SENSOR_CO2 | LOG_SENSOR_HUMIDITY);
	zassert_equal(rec[0], 0xFF);
	zassert_equal(rec[1], 0xFF);
	zassert_equal(rec[2], 0xFF);
	zassert_equal(rec[5], 0x00);
	zassert_equal(rec[6], 0x80); /* 0x8000 */
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.co2_ppm, 500.0f, 0.5f);
	zassert_within(out.humidity_rh, 40.0f, 0.005f);
	zassert_true(isnan(out.temperature_c));
	zassert_true(isnan(out.pressure_hpa));

	/* nothing at all is still a valid record, and not an erased slot */
	in = sample(NAN, NAN, NAN, NAN);
	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_ALL, &in), 0);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_true(isnan(out.co2_ppm) && isnan(out.temperature_c) && isnan(out.humidity_rh) &&
		     isnan(out.pressure_hpa));

	in = sample(500.0f, 21.0f, 40.0f, 1000.0f);
	zassert_equal(datalog_record_encode(rec, 0, &in), 0);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_true(isnan(out.co2_ppm) && isnan(out.temperature_c) && isnan(out.humidity_rh) &&
		     isnan(out.pressure_hpa));
	zassert_false(datalog_slot_is_segment(rec));
}

ZTEST(datalog_record, test_erased_slot)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;

	memset(rec, 0xFF, sizeof(rec));
	zassert_equal(datalog_record_decode(rec, &out), -ENOENT);
}

ZTEST(datalog_record, test_all_zero_slot_is_not_valid)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;

	memset(rec, 0x00, sizeof(rec));
	zassert_equal(datalog_record_decode(rec, &out), -EILSEQ);
}

ZTEST(datalog_record, test_any_flipped_bit_is_detected)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	uint8_t bad[DATALOG_SLOT_SIZE];
	struct phyfob_sample in = sample(800.0f, 23.45f, 55.5f, 1013.25f);
	struct phyfob_sample out;

	datalog_record_encode(rec, LOG_SENSOR_ALL, &in);
	zassert_ok(datalog_record_decode(rec, &out));

	/* CRC8 catches every single bit error. The valid record is far from
	 * all-0xFF, so no flip produces an "erased" slot, and far from the
	 * marker FE FF FF, so no flip makes it look like a segment header. */
	for (int bit = 0; bit < DATALOG_SLOT_SIZE * 8; bit++) {
		memcpy(bad, rec, sizeof(bad));
		bad[bit / 8] ^= BIT(bit % 8);
		zassert_equal(datalog_record_decode(bad, &out), -EILSEQ, "bit %d", bit);
		zassert_false(datalog_slot_is_segment(bad), "bit %d", bit);
	}
}

ZTEST(datalog_record, test_clamping)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;

	/* too high: pressure 2000 hPa (2 000 000), CO2 and humidity 65534,
	 * temperature 32767 */
	struct phyfob_sample hi = sample(70000.0f, 400.0f, 1000.0f, 3000.0f);

	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_ALL, &hi), LOG_SENSOR_ALL);
	zassert_equal(sys_get_le24(&rec[0]), 2000000);
	zassert_equal(sys_get_le16(&rec[3]), 65534);
	zassert_equal((int16_t)sys_get_le16(&rec[5]), 32767);
	zassert_equal(sys_get_le16(&rec[7]), 65534);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.pressure_hpa, 2000.0f, 0.01f);
	zassert_within(out.co2_ppm, 65534.0f, 1.0f);
	zassert_within(out.temperature_c, 327.67f, 0.01f);
	zassert_within(out.humidity_rh, 655.34f, 0.01f);

	/* too low: temperature clamps to -32767, -32768 is "not available" */
	struct phyfob_sample lo = sample(-10.0f, -400.0f, -1.0f, -5.0f);

	zassert_equal(datalog_record_encode(rec, LOG_SENSOR_ALL, &lo), LOG_SENSOR_ALL);
	zassert_equal(sys_get_le24(&rec[0]), 0);
	zassert_equal(sys_get_le16(&rec[3]), 0);
	zassert_equal((int16_t)sys_get_le16(&rec[5]), -32767);
	zassert_equal(sys_get_le16(&rec[7]), 0);
	zassert_ok(datalog_record_decode(rec, &out));
	zassert_within(out.temperature_c, -327.67f, 0.01f);
	zassert_equal(out.pressure_hpa, 0.0f);
	zassert_equal(out.co2_ppm, 0.0f);
	zassert_equal(out.humidity_rh, 0.0f);
}

ZTEST(datalog_record, test_record_is_never_a_segment)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	const float pressures[] = {0.0f, 300.0f, 1013.25f, 1999.9f, 2000.0f, 3000.0f, 1e9f, NAN};

	for (size_t i = 0; i < ARRAY_SIZE(pressures); i++) {
		struct phyfob_sample in = sample(800.0f, 20.0f, 50.0f, pressures[i]);

		datalog_record_encode(rec, LOG_SENSOR_ALL, &in);
		zassert_false(datalog_slot_is_segment(rec), "pressure %d", (int)i);
	}

	/* pressure not requested */
	struct phyfob_sample co2_only = sample(400.0f, NAN, NAN, NAN);

	datalog_record_encode(rec, LOG_SENSOR_CO2, &co2_only);
	zassert_false(datalog_slot_is_segment(rec));

	/* nothing at all */
	datalog_record_encode(rec, 0, &co2_only);
	zassert_false(datalog_slot_is_segment(rec));
}

/* --- export to the v1 wire format ----------------------------------------- */

ZTEST(datalog_record, test_export_all_values)
{
	/* float32 little endian, by hand:
	 *   800.0   = 0x44480000 -> 00 00 48 44
	 *   23.5    = 0x41BC0000 -> 00 00 BC 41
	 *   55.5    = 0x425E0000 -> 00 00 5E 42
	 *   1013.25 = 0x447D5000 -> 00 50 7D 44
	 * time 3600 s = 0x00000E10 -> 10 0E 00 00 */
	const struct phyfob_sample in = sample(800.0f, 23.5f, 55.5f, 1013.25f);
	const uint8_t expected[] = {0x10, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x48, 0x44,
				    0x00, 0x00, 0xBC, 0x41, 0x00, 0x00, 0x5E, 0x42,
				    0x00, 0x50, 0x7D, 0x44};
	uint8_t out[DATALOG_EXPORT_MAX_SIZE + 1];

	memset(out, 0xAA, sizeof(out));
	zassert_equal(datalog_record_export(out, 3600, LOG_SENSOR_ALL, &in), 20);
	zassert_equal(sizeof(expected), DATALOG_EXPORT_MAX_SIZE);
	zassert_mem_equal(out, expected, sizeof(expected));
	zassert_equal(out[20], 0xAA, "no byte beyond the returned length");
}

ZTEST(datalog_record, test_export_negative_time)
{
	/* -3600 = 0xFFFFF1F0 -> F0 F1 FF FF */
	const struct phyfob_sample in = sample(800.0f, 0, 0, 0);
	const uint8_t expected[] = {0xF0, 0xF1, 0xFF, 0xFF, 0x00, 0x00, 0x48, 0x44};
	uint8_t out[DATALOG_EXPORT_MAX_SIZE];

	zassert_equal(datalog_record_export(out, -3600, LOG_SENSOR_CO2, &in), 8);
	zassert_mem_equal(out, expected, sizeof(expected));
}

ZTEST(datalog_record, test_export_partial_mask)
{
	/* temperature + pressure: time, then 23.5 and 1013.25; the order is
	 * CO2, temperature, humidity, pressure regardless of the sample's
	 * other fields */
	const struct phyfob_sample in = sample(800.0f, 23.5f, 55.5f, 1013.25f);
	const uint8_t expected[] = {0x10, 0x0E, 0x00, 0x00, 0x00, 0x00, 0xBC, 0x41,
				    0x00, 0x50, 0x7D, 0x44};
	uint8_t out[DATALOG_EXPORT_MAX_SIZE];

	zassert_equal(datalog_record_export(out, 3600,
					    LOG_SENSOR_TEMPERATURE | LOG_SENSOR_PRESSURE, &in),
		      12);
	zassert_mem_equal(out, expected, sizeof(expected));

	/* time only */
	zassert_equal(datalog_record_export(out, 5, 0, &in), 4);
	zassert_equal(sys_get_le32(out), 5);
}

ZTEST(datalog_record, test_export_missing_value_is_nan)
{
	const struct phyfob_sample in = sample(NAN, 23.5f, NAN, NAN);
	uint8_t out[DATALOG_EXPORT_MAX_SIZE];
	uint32_t raw;
	float value;

	zassert_equal(datalog_record_export(out, 0, LOG_SENSOR_ALL, &in), 20);
	raw = sys_get_le32(&out[4]); /* CO2 */
	memcpy(&value, &raw, sizeof(value));
	zassert_true(isnan(value));
	raw = sys_get_le32(&out[8]); /* temperature */
	memcpy(&value, &raw, sizeof(value));
	zassert_equal(value, 23.5f);
	raw = sys_get_le32(&out[12]); /* humidity */
	memcpy(&value, &raw, sizeof(value));
	zassert_true(isnan(value));
}

ZTEST_SUITE(datalog_record, NULL, NULL, NULL, NULL, NULL);
