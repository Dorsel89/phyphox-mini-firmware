#include "datalog/datalog_record.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#define HEADER_MAGIC   0x32474c50UL /* "PLG2" */
#define HEADER_VERSION 1

#define NONE_U32 UINT32_MAX
#define NONE_U16 UINT16_MAX
#define NONE_I16 INT16_MAX

#define CRC8_POLY 0x07

static uint8_t record_crc(const uint8_t *rec)
{
	/* Initial value 0xFF: a slot of all zeros must not pass as valid. */
	return crc8(rec, DATALOG_SLOT_SIZE - 1, CRC8_POLY, 0xFF, false);
}

void datalog_header_encode(uint8_t *out, uint32_t seq)
{
	memset(out, 0xFF, DATALOG_SLOT_SIZE);
	sys_put_le32(HEADER_MAGIC, &out[0]);
	sys_put_le32(seq, &out[4]);
	out[8] = HEADER_VERSION;
	sys_put_le32(crc32_ieee(out, 12), &out[12]);
}

int datalog_header_decode(const uint8_t *in, uint32_t *seq)
{
	if (sys_get_le32(&in[0]) != HEADER_MAGIC || in[8] != HEADER_VERSION ||
	    sys_get_le32(&in[12]) != crc32_ieee(in, 12)) {
		return -ENOENT;
	}
	*seq = sys_get_le32(&in[4]);
	return 0;
}

/* Scale and round; false if the value is missing or NAN. */
static bool scaled(uint8_t mask, uint8_t bit, float value, float factor, int32_t min, int32_t max,
		   int32_t *out)
{
	if (!(mask & bit) || isnan(value)) {
		return false;
	}
	/* via float so that out-of-range values clamp instead of overflowing */
	*out = (int32_t)CLAMP(roundf(value * factor), (float)min, (float)max);
	return true;
}

void datalog_record_encode(uint8_t *out, uint32_t time_s, uint8_t mask,
			   const struct phyfob_sample *sample)
{
	uint8_t stored_mask = 0;
	int32_t val;

	sys_put_le32(time_s, &out[0]);

	/* 0.1 Pa: 1 hPa = 1000 units. 2000 hPa is far beyond the sensor. */
	if (scaled(mask, LOG_SENSOR_PRESSURE, sample->pressure_hpa, 1000.0f, 0, 2000000, &val)) {
		sys_put_le32((uint32_t)val, &out[4]);
		stored_mask |= LOG_SENSOR_PRESSURE;
	} else {
		sys_put_le32(NONE_U32, &out[4]);
	}

	if (scaled(mask, LOG_SENSOR_CO2, sample->co2_ppm, 1.0f, 0, NONE_U16 - 1, &val)) {
		sys_put_le16((uint16_t)val, &out[8]);
		stored_mask |= LOG_SENSOR_CO2;
	} else {
		sys_put_le16(NONE_U16, &out[8]);
	}

	if (scaled(mask, LOG_SENSOR_TEMPERATURE, sample->temperature_c, 100.0f, INT16_MIN,
		   NONE_I16 - 1, &val)) {
		sys_put_le16((uint16_t)(int16_t)val, &out[10]);
		stored_mask |= LOG_SENSOR_TEMPERATURE;
	} else {
		sys_put_le16((uint16_t)NONE_I16, &out[10]);
	}

	if (scaled(mask, LOG_SENSOR_HUMIDITY, sample->humidity_rh, 100.0f, 0, NONE_U16 - 1, &val)) {
		sys_put_le16((uint16_t)val, &out[12]);
		stored_mask |= LOG_SENSOR_HUMIDITY;
	} else {
		sys_put_le16(NONE_U16, &out[12]);
	}

	out[14] = stored_mask;
	out[15] = record_crc(out);
}

int datalog_record_decode(const uint8_t *in, uint32_t *time_s, uint8_t *mask,
			  struct phyfob_sample *sample)
{
	bool erased = true;

	for (size_t i = 0; i < DATALOG_SLOT_SIZE; i++) {
		if (in[i] != 0xFF) {
			erased = false;
			break;
		}
	}
	if (erased) {
		return -ENOENT;
	}
	if (in[15] != record_crc(in)) {
		return -EILSEQ;
	}

	*time_s = sys_get_le32(&in[0]);
	*mask = in[14] & LOG_SENSOR_ALL;
	*sample = (struct phyfob_sample){NAN, NAN, NAN, NAN};

	if (*mask & LOG_SENSOR_PRESSURE) {
		sample->pressure_hpa = (float)sys_get_le32(&in[4]) / 1000.0f;
	}
	if (*mask & LOG_SENSOR_CO2) {
		sample->co2_ppm = (float)sys_get_le16(&in[8]);
	}
	if (*mask & LOG_SENSOR_TEMPERATURE) {
		sample->temperature_c = (float)(int16_t)sys_get_le16(&in[10]) / 100.0f;
	}
	if (*mask & LOG_SENSOR_HUMIDITY) {
		sample->humidity_rh = (float)sys_get_le16(&in[12]) / 100.0f;
	}
	return 0;
}

size_t datalog_record_export(uint8_t *out, int32_t rel_time_s, uint8_t layout_mask,
			     const struct phyfob_sample *sample)
{
	uint8_t *pos = out;

	sys_put_le32((uint32_t)rel_time_s, pos);
	pos += 4;

	if (layout_mask & LOG_SENSOR_CO2) {
		pos = phyfob_put_float(pos, sample->co2_ppm);
	}
	if (layout_mask & LOG_SENSOR_TEMPERATURE) {
		pos = phyfob_put_float(pos, sample->temperature_c);
	}
	if (layout_mask & LOG_SENSOR_HUMIDITY) {
		pos = phyfob_put_float(pos, sample->humidity_rh);
	}
	if (layout_mask & LOG_SENSOR_PRESSURE) {
		pos = phyfob_put_float(pos, sample->pressure_hpa);
	}
	return (size_t)(pos - out);
}
