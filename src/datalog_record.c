#include "datalog_record.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#define SEGMENT_MARKER  0xFFFFFEUL
#define SEGMENT_VERSION 2
#define SEGMENT_CRC_POS (DATALOG_SEGMENT_SIZE - 4)
#define FLAG_UTC        BIT(0)

#define NONE_U24 0xFFFFFFUL
#define NONE_U16 UINT16_MAX
#define NONE_I16 INT16_MIN

#define CRC8_POLY 0x07

/* Little endian float32 at dst; returns the next write position. */
static uint8_t *put_float(uint8_t *dst, float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	sys_put_le32(bits, dst);
	return dst + 4;
}

static uint8_t record_crc(const uint8_t *rec)
{
	/* Initial value 0xFF: a slot of all zeros must not pass as valid. */
	return crc8(rec, DATALOG_SLOT_SIZE - 1, CRC8_POLY, 0xFF, false);
}

void datalog_segment_encode(uint8_t *out, const struct datalog_segment *seg)
{
	memset(out, 0xFF, DATALOG_SEGMENT_SIZE);
	sys_put_le24(SEGMENT_MARKER, &out[0]);
	out[3] = SEGMENT_VERSION;
	sys_put_le32(seg->seq, &out[4]);
	sys_put_le16(seg->session, &out[8]);
	sys_put_le16(seg->interval_s, &out[10]);
	out[12] = seg->mask & DATALOG_REC_ALL;
	out[13] = seg->utc_valid ? FLAG_UTC : 0;
	sys_put_le32(seg->clock_s, &out[14]);
	sys_put_le32(seg->utc_valid ? seg->utc_s : 0, &out[18]);
	sys_put_le32(crc32_ieee(out, SEGMENT_CRC_POS), &out[SEGMENT_CRC_POS]);
}

int datalog_segment_decode(const uint8_t *in, struct datalog_segment *seg)
{
	if (!datalog_slot_is_segment(in) || in[3] != SEGMENT_VERSION ||
	    sys_get_le32(&in[SEGMENT_CRC_POS]) != crc32_ieee(in, SEGMENT_CRC_POS)) {
		return -ENOENT;
	}
	seg->seq = sys_get_le32(&in[4]);
	seg->session = sys_get_le16(&in[8]);
	seg->interval_s = sys_get_le16(&in[10]);
	seg->mask = in[12] & DATALOG_REC_ALL;
	seg->utc_valid = (in[13] & FLAG_UTC) != 0;
	seg->clock_s = sys_get_le32(&in[14]);
	seg->utc_s = seg->utc_valid ? sys_get_le32(&in[18]) : 0;
	return 0;
}

bool datalog_slot_is_segment(const uint8_t *slot)
{
	return sys_get_le24(slot) == SEGMENT_MARKER;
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

uint8_t datalog_record_encode(uint8_t *out, uint8_t mask, const struct datalog_sample *sample)
{
	uint8_t stored_mask = 0;
	int32_t val;

	/* 0.1 Pa: 1 hPa = 1000 units. 2000 hPa is far beyond the sensor and
	 * far below the values that mean "not available" or "segment header". */
	if (scaled(mask, DATALOG_REC_PRESSURE, sample->pressure_hpa, 1000.0f, 0, 2000000, &val)) {
		sys_put_le24((uint32_t)val, &out[0]);
		stored_mask |= DATALOG_REC_PRESSURE;
	} else {
		sys_put_le24(NONE_U24, &out[0]);
	}

	if (scaled(mask, DATALOG_REC_CO2, sample->co2_ppm, 1.0f, 0, NONE_U16 - 1, &val)) {
		sys_put_le16((uint16_t)val, &out[3]);
		stored_mask |= DATALOG_REC_CO2;
	} else {
		sys_put_le16(NONE_U16, &out[3]);
	}

	if (scaled(mask, DATALOG_REC_TEMPERATURE, sample->temperature_c, 100.0f, NONE_I16 + 1,
		   INT16_MAX, &val)) {
		sys_put_le16((uint16_t)(int16_t)val, &out[5]);
		stored_mask |= DATALOG_REC_TEMPERATURE;
	} else {
		sys_put_le16((uint16_t)NONE_I16, &out[5]);
	}

	if (scaled(mask, DATALOG_REC_HUMIDITY, sample->humidity_rh, 100.0f, 0, NONE_U16 - 1, &val)) {
		sys_put_le16((uint16_t)val, &out[7]);
		stored_mask |= DATALOG_REC_HUMIDITY;
	} else {
		sys_put_le16(NONE_U16, &out[7]);
	}

	out[9] = record_crc(out);
	return stored_mask;
}

int datalog_record_decode(const uint8_t *in, struct datalog_sample *sample)
{
	bool erased = true;
	uint32_t pressure;
	uint16_t co2;
	int16_t temp;
	uint16_t hum;

	for (size_t i = 0; i < DATALOG_SLOT_SIZE; i++) {
		if (in[i] != 0xFF) {
			erased = false;
			break;
		}
	}
	if (erased) {
		return -ENOENT;
	}
	if (in[9] != record_crc(in)) {
		return -EILSEQ;
	}

	pressure = sys_get_le24(&in[0]);
	co2 = sys_get_le16(&in[3]);
	temp = (int16_t)sys_get_le16(&in[5]);
	hum = sys_get_le16(&in[7]);

	sample->pressure_hpa = (pressure == NONE_U24) ? NAN : (float)pressure / 1000.0f;
	sample->co2_ppm = (co2 == NONE_U16) ? NAN : (float)co2;
	sample->temperature_c = (temp == NONE_I16) ? NAN : (float)temp / 100.0f;
	sample->humidity_rh = (hum == NONE_U16) ? NAN : (float)hum / 100.0f;
	return 0;
}

size_t datalog_record_export(uint8_t *out, int32_t rel_time_s, uint8_t layout_mask,
			     const struct datalog_sample *sample)
{
	uint8_t *pos = out;

	sys_put_le32((uint32_t)rel_time_s, pos);
	pos += 4;

	if (layout_mask & DATALOG_REC_CO2) {
		pos = put_float(pos, sample->co2_ppm);
	}
	if (layout_mask & DATALOG_REC_TEMPERATURE) {
		pos = put_float(pos, sample->temperature_c);
	}
	if (layout_mask & DATALOG_REC_HUMIDITY) {
		pos = put_float(pos, sample->humidity_rh);
	}
	if (layout_mask & DATALOG_REC_PRESSURE) {
		pos = put_float(pos, sample->pressure_hpa);
	}
	return (size_t)(pos - out);
}

size_t datalog_export_size(uint8_t layout_mask)
{
	size_t n = 0;

	for (uint8_t bits = layout_mask & DATALOG_REC_ALL; bits; bits &= bits - 1) {
		n++;
	}
	return 4 + 4 * n;
}
