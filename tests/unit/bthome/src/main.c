/*
 * Unit test of bthome_build() (app/src/ble/bthome.c).
 *
 * Layout of the service data, from bthome.c:
 *   D2 FC          service UUID 0xFCD2, little endian
 *   40             device info (version 2, not encrypted, regular interval)
 *   00 <id>        object 0x00: packet id
 *   02 <i16 LE>    temperature, 0.01 degC
 *   03 <u16 LE>    humidity, 0.01 %
 *   04 <u24 LE>    pressure, 0.01 hPa
 *   12 <u16 LE>    CO2, 1 ppm
 * Objects appear in ascending id order, and only those selected in the mask.
 */

#include <math.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "ble/bthome.h"

#define HEAD(id) 0xD2, 0xFC, 0x40, 0x00, (id)

static size_t build(const struct bthome_msg *msg, uint8_t id, uint8_t *buf)
{
	memset(buf, 0xAA, BTHOME_MAX_LEN + 2);
	return bthome_build(buf, id, msg);
}

ZTEST(bthome, test_all_values)
{
	/* 23.5 degC    -> 2350  = 0x092E -> 2E 09
	 * 55.5 %       -> 5550  = 0x15AE -> AE 15
	 * 1013.25 hPa  -> 101325 = 0x018BCD -> CD 8B 01
	 * 800 ppm      -> 0x0320 -> 20 03
	 * All inputs are exact in float, so the rounding is not in question. */
	const struct bthome_msg msg = {.mask = LOG_SENSOR_ALL,
				       .co2_ppm = 800.0f,
				       .temperature_c = 23.5f,
				       .humidity_rh = 55.5f,
				       .pressure_hpa = 1013.25f};
	const uint8_t expected[] = {HEAD(0x2A), 0x02, 0x2E, 0x09, 0x03, 0xAE, 0x15,
				    0x04, 0xCD, 0x8B, 0x01, 0x12, 0x20, 0x03};
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len = build(&msg, 0x2A, buf);

	zassert_equal(len, sizeof(expected));
	zassert_equal(len, BTHOME_MAX_LEN);
	zassert_mem_equal(buf, expected, sizeof(expected));
	/* nothing written beyond the returned length */
	zassert_equal(buf[len], 0xAA);
}

ZTEST(bthome, test_single_values)
{
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len;

	/* CO2 1234 = 0x04D2 */
	const struct bthome_msg co2 = {.mask = LOG_SENSOR_CO2, .co2_ppm = 1234.0f,
				       .temperature_c = 99.0f};
	const uint8_t exp_co2[] = {HEAD(0x01), 0x12, 0xD2, 0x04};

	len = build(&co2, 0x01, buf);
	zassert_equal(len, sizeof(exp_co2));
	zassert_mem_equal(buf, exp_co2, len);

	/* humidity only: 40.0 % -> 4000 = 0x0FA0 */
	const struct bthome_msg hum = {.mask = LOG_SENSOR_HUMIDITY, .humidity_rh = 40.0f};
	const uint8_t exp_hum[] = {HEAD(0xFF), 0x03, 0xA0, 0x0F};

	len = build(&hum, 0xFF, buf);
	zassert_equal(len, sizeof(exp_hum));
	zassert_mem_equal(buf, exp_hum, len);
}

ZTEST(bthome, test_ascending_order_for_subset)
{
	/* mask CO2 + temperature: temperature (0x02) must come before CO2 (0x12)
	 * although the CO2 bit is the lower one in the mask.
	 * 20.0 degC -> 2000 = 0x07D0, 400 ppm -> 0x0190 */
	const struct bthome_msg msg = {.mask = LOG_SENSOR_CO2 | LOG_SENSOR_TEMPERATURE,
				       .co2_ppm = 400.0f, .temperature_c = 20.0f};
	const uint8_t expected[] = {HEAD(0x07), 0x02, 0xD0, 0x07, 0x12, 0x90, 0x01};
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len = build(&msg, 0x07, buf);

	zassert_equal(len, sizeof(expected));
	zassert_mem_equal(buf, expected, len);
}

ZTEST(bthome, test_mask_zero)
{
	const struct bthome_msg msg = {.mask = 0, .co2_ppm = 1.0f, .temperature_c = 2.0f,
				       .humidity_rh = 3.0f, .pressure_hpa = 4.0f};
	const struct bthome_msg unknown_bits = {.mask = 0xF0, .co2_ppm = 1.0f};
	uint8_t buf[BTHOME_MAX_LEN + 2];

	zassert_equal(build(&msg, 1, buf), 0);
	/* bits that select no value count as "nothing" too */
	zassert_equal(build(&unknown_bits, 1, buf), 0);
}

ZTEST(bthome, test_negative_temperature)
{
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len;

	/* -5.25 degC -> -525 -> 65536 - 525 = 65011 = 0xFDF3 -> F3 FD */
	const struct bthome_msg a = {.mask = LOG_SENSOR_TEMPERATURE, .temperature_c = -5.25f};
	const uint8_t exp_a[] = {HEAD(0x00), 0x02, 0xF3, 0xFD};

	len = build(&a, 0, buf);
	zassert_equal(len, sizeof(exp_a));
	zassert_mem_equal(buf, exp_a, len);

	/* -40.0 degC -> -4000 -> 65536 - 4000 = 61536 = 0xF060 -> 60 F0 */
	const struct bthome_msg b = {.mask = LOG_SENSOR_TEMPERATURE, .temperature_c = -40.0f};
	const uint8_t exp_b[] = {HEAD(0x00), 0x02, 0x60, 0xF0};

	len = build(&b, 0, buf);
	zassert_equal(len, sizeof(exp_b));
	zassert_mem_equal(buf, exp_b, len);
}

ZTEST(bthome, test_clamping)
{
	/* temperature int16: 1000 degC -> 100000 -> 0x7FFF; -1000 -> 0x8000
	 * humidity u16:      1000 %    -> 100000 -> 0xFFFF; -5 -> 0
	 * pressure u24:      1e6 hPa   -> 1e8    -> 0xFFFFFF; -1 -> 0
	 * CO2 u16:           70000     -> 0xFFFF;  -3 -> 0 */
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len;

	const struct bthome_msg hi = {.mask = LOG_SENSOR_ALL, .co2_ppm = 70000.0f,
				      .temperature_c = 1000.0f, .humidity_rh = 1000.0f,
				      .pressure_hpa = 1.0e6f};
	const uint8_t exp_hi[] = {HEAD(0x00), 0x02, 0xFF, 0x7F, 0x03, 0xFF, 0xFF,
				  0x04, 0xFF, 0xFF, 0xFF, 0x12, 0xFF, 0xFF};
	const struct bthome_msg lo = {.mask = LOG_SENSOR_ALL, .co2_ppm = -3.0f,
				      .temperature_c = -1000.0f, .humidity_rh = -5.0f,
				      .pressure_hpa = -1.0f};
	const uint8_t exp_lo[] = {HEAD(0x00), 0x02, 0x00, 0x80, 0x03, 0x00, 0x00,
				  0x04, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00};

	len = build(&hi, 0, buf);
	zassert_equal(len, sizeof(exp_hi));
	zassert_mem_equal(buf, exp_hi, len);

	len = build(&lo, 0, buf);
	zassert_equal(len, sizeof(exp_lo));
	zassert_mem_equal(buf, exp_lo, len);
}

ZTEST(bthome, test_nan)
{
	/* scale() maps NAN to the lower limit of the type: INT16_MIN (0x8000)
	 * for the temperature, 0 for all unsigned values. */
	const struct bthome_msg msg = {.mask = LOG_SENSOR_ALL, .co2_ppm = NAN,
				       .temperature_c = NAN, .humidity_rh = NAN,
				       .pressure_hpa = NAN};
	const uint8_t expected[] = {HEAD(0x00), 0x02, 0x00, 0x80, 0x03, 0x00, 0x00,
				    0x04, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00};
	uint8_t buf[BTHOME_MAX_LEN + 2];
	size_t len = build(&msg, 0, buf);

	zassert_equal(len, sizeof(expected));
	zassert_mem_equal(buf, expected, len);
}

ZTEST_SUITE(bthome, NULL, NULL, NULL, NULL, NULL);
