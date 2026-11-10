/*
 * Unit test of the flash formats of the datalogger
 * (app/src/datalog/datalog_record.c).
 *
 * Record layout (16 bytes, little endian):
 *   0 time u32 | 4 pressure u32 0.1 Pa | 8 co2 u16 ppm | 10 temp i16 0.01 degC
 *   12 humidity u16 0.01 %RH | 14 mask u8 | 15 crc8
 * Sector header: 0 magic "PLG2" | 4 seq u32 | 8 version 1 | 9..11 0xFF | 12 crc32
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

/* --- sector header -------------------------------------------------------- */

ZTEST(datalog_record, test_header_round_trip)
{
	const uint32_t seqs[] = {0, 1, 0x11223344, 0xFFFFFFFE, 0xFFFFFFFF};

	for (size_t i = 0; i < ARRAY_SIZE(seqs); i++) {
		uint8_t hdr[DATALOG_SLOT_SIZE];
		uint32_t seq = 0xDEADBEEF;

		datalog_header_encode(hdr, seqs[i]);
		zassert_ok(datalog_header_decode(hdr, &seq));
		zassert_equal(seq, seqs[i]);
	}
}

ZTEST(datalog_record, test_header_layout)
{
	uint8_t hdr[DATALOG_SLOT_SIZE];

	datalog_header_encode(hdr, 0x11223344);

	/* magic "PLG2" = 0x32474C50 little endian */
	zassert_equal(hdr[0], 0x50);
	zassert_equal(hdr[1], 0x4C);
	zassert_equal(hdr[2], 0x47);
	zassert_equal(hdr[3], 0x32);
	/* sequence number */
	zassert_equal(hdr[4], 0x44);
	zassert_equal(hdr[5], 0x33);
	zassert_equal(hdr[6], 0x22);
	zassert_equal(hdr[7], 0x11);
	/* version, padding */
	zassert_equal(hdr[8], 0x01);
	zassert_equal(hdr[9], 0xFF);
	zassert_equal(hdr[10], 0xFF);
	zassert_equal(hdr[11], 0xFF);
	/* CRC32 over the first 12 bytes */
	zassert_equal(sys_get_le32(&hdr[12]), crc32_ieee(hdr, 12));
}

ZTEST(datalog_record, test_header_rejects_damage)
{
	uint8_t hdr[DATALOG_SLOT_SIZE];
	uint8_t bad[DATALOG_SLOT_SIZE];
	uint32_t seq;

	datalog_header_encode(hdr, 42);

	/* any single flipped bit: wrong magic, version or CRC */
	for (int bit = 0; bit < DATALOG_SLOT_SIZE * 8; bit++) {
		memcpy(bad, hdr, sizeof(bad));
		bad[bit / 8] ^= BIT(bit % 8);
		zassert_equal(datalog_header_decode(bad, &seq), -ENOENT, "bit %d", bit);
	}

	/* wrong magic with a matching CRC is still not a header */
	memcpy(bad, hdr, sizeof(bad));
	bad[0] = 'X';
	sys_put_le32(crc32_ieee(bad, 12), &bad[12]);
	zassert_equal(datalog_header_decode(bad, &seq), -ENOENT);

	/* unknown version with a matching CRC */
	memcpy(bad, hdr, sizeof(bad));
	bad[8] = 2;
	sys_put_le32(crc32_ieee(bad, 12), &bad[12]);
	zassert_equal(datalog_header_decode(bad, &seq), -ENOENT);
}

ZTEST(datalog_record, test_header_rejects_erased_and_zero)
{
	uint8_t slot[DATALOG_SLOT_SIZE];
	uint32_t seq;

	memset(slot, 0xFF, sizeof(slot));
	zassert_equal(datalog_header_decode(slot, &seq), -ENOENT);
	memset(slot, 0x00, sizeof(slot));
	zassert_equal(datalog_header_decode(slot, &seq), -ENOENT);
}

/* --- record --------------------------------------------------------------- */

ZTEST(datalog_record, test_record_round_trip_all_values)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample in = sample(800.0f, 23.45f, 55.5f, 1013.25f);
	struct phyfob_sample out;
	uint32_t time_s = 0;
	uint8_t mask = 0;

	datalog_record_encode(rec, 0x01020304, LOG_SENSOR_ALL, &in);

	/* stored with the documented scaling */
	zassert_equal(sys_get_le32(&rec[0]), 0x01020304);
	zassert_equal(sys_get_le32(&rec[4]), 1013250); /* 0.1 Pa */
	zassert_equal(sys_get_le16(&rec[8]), 800);     /* 1 ppm */
	zassert_equal((int16_t)sys_get_le16(&rec[10]), 2345); /* 0.01 degC */
	zassert_equal(sys_get_le16(&rec[12]), 5550);   /* 0.01 %RH */
	zassert_equal(rec[14], LOG_SENSOR_ALL);

	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(time_s, 0x01020304);
	zassert_equal(mask, LOG_SENSOR_ALL);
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
	uint32_t time_s;
	uint8_t mask;

	datalog_record_encode(rec, 7, LOG_SENSOR_TEMPERATURE, &in);

	/* -525 = 0xFDF3 in two's complement */
	zassert_equal(rec[10], 0xF3);
	zassert_equal(rec[11], 0xFD);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(mask, LOG_SENSOR_TEMPERATURE);
	zassert_within(out.temperature_c, -5.25f, 0.005f);

	in = sample(NAN, -40.0f, NAN, NAN);
	datalog_record_encode(rec, 7, LOG_SENSOR_TEMPERATURE, &in);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_within(out.temperature_c, -40.0f, 0.005f);
}

ZTEST(datalog_record, test_nan_and_cleared_mask_bits)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;
	uint32_t time_s;
	uint8_t mask;

	/* NAN in a requested value: bit cleared in the stored mask, NAN on decode */
	struct phyfob_sample in = sample(NAN, 21.0f, NAN, 1000.0f);

	datalog_record_encode(rec, 1, LOG_SENSOR_ALL, &in);
	zassert_equal(rec[14], LOG_SENSOR_TEMPERATURE | LOG_SENSOR_PRESSURE);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(mask, LOG_SENSOR_TEMPERATURE | LOG_SENSOR_PRESSURE);
	zassert_true(isnan(out.co2_ppm));
	zassert_true(isnan(out.humidity_rh));
	zassert_within(out.temperature_c, 21.0f, 0.005f);
	zassert_within(out.pressure_hpa, 1000.0f, 0.001f);

	/* a value that was not requested is not stored, even if it is a number */
	in = sample(500.0f, 21.0f, 40.0f, 1000.0f);
	datalog_record_encode(rec, 1, LOG_SENSOR_CO2 | LOG_SENSOR_HUMIDITY, &in);
	zassert_equal(rec[14], LOG_SENSOR_CO2 | LOG_SENSOR_HUMIDITY);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(mask, LOG_SENSOR_CO2 | LOG_SENSOR_HUMIDITY);
	zassert_within(out.co2_ppm, 500.0f, 0.5f);
	zassert_within(out.humidity_rh, 40.0f, 0.005f);
	zassert_true(isnan(out.temperature_c));
	zassert_true(isnan(out.pressure_hpa));

	/* nothing valid at all is still a valid record */
	in = sample(NAN, NAN, NAN, NAN);
	datalog_record_encode(rec, 9, LOG_SENSOR_ALL, &in);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(mask, 0);
	zassert_equal(time_s, 9);
	zassert_true(isnan(out.co2_ppm) && isnan(out.temperature_c) && isnan(out.humidity_rh) &&
		     isnan(out.pressure_hpa));
}

ZTEST(datalog_record, test_erased_slot)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;
	uint32_t time_s;
	uint8_t mask;

	memset(rec, 0xFF, sizeof(rec));
	zassert_equal(datalog_record_decode(rec, &time_s, &mask, &out), -ENOENT);
}

ZTEST(datalog_record, test_all_zero_slot_is_not_valid)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;
	uint32_t time_s;
	uint8_t mask;

	memset(rec, 0x00, sizeof(rec));
	zassert_not_equal(datalog_record_decode(rec, &time_s, &mask, &out), 0);
	zassert_equal(datalog_record_decode(rec, &time_s, &mask, &out), -EILSEQ);
}

ZTEST(datalog_record, test_any_flipped_bit_is_detected)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	uint8_t bad[DATALOG_SLOT_SIZE];
	struct phyfob_sample in = sample(800.0f, 23.45f, 55.5f, 1013.25f);
	struct phyfob_sample out;
	uint32_t time_s;
	uint8_t mask;

	datalog_record_encode(rec, 12345, LOG_SENSOR_ALL, &in);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));

	for (int bit = 0; bit < DATALOG_SLOT_SIZE * 8; bit++) {
		memcpy(bad, rec, sizeof(bad));
		bad[bit / 8] ^= BIT(bit % 8);
		zassert_equal(datalog_record_decode(bad, &time_s, &mask, &out), -EILSEQ,
			      "bit %d", bit);
	}
}

ZTEST(datalog_record, test_clamping)
{
	uint8_t rec[DATALOG_SLOT_SIZE];
	struct phyfob_sample out;
	uint32_t time_s;
	uint8_t mask;

	/* too high: pressure 2000 hPa (2 000 000), CO2 and humidity 65534,
	 * temperature 32766 (the value 32767 means "not available") */
	struct phyfob_sample hi = sample(70000.0f, 400.0f, 1000.0f, 3000.0f);

	datalog_record_encode(rec, 0, LOG_SENSOR_ALL, &hi);
	zassert_equal(rec[14], LOG_SENSOR_ALL);
	zassert_equal(sys_get_le32(&rec[4]), 2000000);
	zassert_equal(sys_get_le16(&rec[8]), 65534);
	zassert_equal((int16_t)sys_get_le16(&rec[10]), 32766);
	zassert_equal(sys_get_le16(&rec[12]), 65534);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_within(out.pressure_hpa, 2000.0f, 0.01f);
	zassert_within(out.co2_ppm, 65534.0f, 1.0f);
	zassert_within(out.temperature_c, 327.66f, 0.01f);
	zassert_within(out.humidity_rh, 655.34f, 0.01f);

	/* too low */
	struct phyfob_sample lo = sample(-10.0f, -400.0f, -1.0f, -5.0f);

	datalog_record_encode(rec, 0, LOG_SENSOR_ALL, &lo);
	zassert_equal(sys_get_le32(&rec[4]), 0);
	zassert_equal(sys_get_le16(&rec[8]), 0);
	zassert_equal((int16_t)sys_get_le16(&rec[10]), -32768);
	zassert_equal(sys_get_le16(&rec[12]), 0);
	zassert_ok(datalog_record_decode(rec, &time_s, &mask, &out));
	zassert_equal(mask, LOG_SENSOR_ALL);
	zassert_within(out.temperature_c, -327.68f, 0.01f);
	zassert_equal(out.pressure_hpa, 0.0f);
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
