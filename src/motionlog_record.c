#include "motionlog_record.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#define MOTION_MARKER  0x554D4950UL
#define MOTION_VERSION 1
#define MOTION_CRC_POS 28

#define CRC8_POLY 0x07

static uint8_t field_crc(const uint8_t *data, size_t len)
{
	/* Initial value 0xFF, like the environment records. */
	return crc8(data, len, CRC8_POLY, 0xFF, false);
}

static bool all_erased(const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (data[i] != 0xFF) {
			return false;
		}
	}
	return true;
}

static uint8_t *put_float(uint8_t *dst, float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	sys_put_le32(bits, dst);
	return dst + 4;
}

static size_t sensor_count(uint8_t sensors)
{
	size_t n = 0;

	for (uint8_t bits = sensors & MOTION_SENSOR_ALL; bits; bits &= bits - 1) {
		n++;
	}
	return n;
}

void motion_sector_encode(uint8_t *out, const struct motion_sector *sec)
{
	memset(out, 0xFF, MOTION_HEADER_SIZE);
	sys_put_le32(MOTION_MARKER, &out[0]);
	out[4] = MOTION_VERSION;
	out[5] = sec->sensors & MOTION_SENSOR_ALL;
	out[6] = sec->odr;
	out[7] = (sec->range_acc & 0x0F) | ((sec->range_gyr & 0x0F) << 4);
	sys_put_le32(sec->seq, &out[8]);
	sys_put_le16(sec->session, &out[12]);
	sys_put_le16(sec->rec, &out[14]);
	sys_put_le32(sec->clock_s, &out[16]);
	sys_put_le16(sec->clock_frac, &out[20]);
	out[22] = sec->flags;
	out[23] = (uint8_t)sec->freq_fine;
	sys_put_le32(sec->period_ns, &out[24]);
	sys_put_le32(crc32_ieee(out, MOTION_CRC_POS), &out[MOTION_CRC_POS]);
}

int motion_sector_decode(const uint8_t *in, struct motion_sector *sec)
{
	if (!motion_is_sector(in) || in[4] != MOTION_VERSION ||
	    sys_get_le32(&in[MOTION_CRC_POS]) != crc32_ieee(in, MOTION_CRC_POS)) {
		return -ENOENT;
	}
	sec->sensors = in[5] & MOTION_SENSOR_ALL;
	sec->odr = in[6];
	sec->range_acc = in[7] & 0x0F;
	sec->range_gyr = in[7] >> 4;
	sec->seq = sys_get_le32(&in[8]);
	sec->session = sys_get_le16(&in[12]);
	sec->rec = sys_get_le16(&in[14]);
	sec->clock_s = sys_get_le32(&in[16]);
	sec->clock_frac = sys_get_le16(&in[20]);
	sec->flags = in[22];
	sec->freq_fine = (int8_t)in[23];
	sec->period_ns = sys_get_le32(&in[24]);
	return 0;
}

bool motion_is_sector(const uint8_t *in)
{
	return sys_get_le32(in) == MOTION_MARKER;
}

void motion_count_encode(uint8_t *out, uint16_t count)
{
	sys_put_le16(count, &out[0]);
	out[2] = field_crc(out, 2);
}

int motion_count_decode(const uint8_t *in, uint16_t *count)
{
	/* A sector never holds 0xFFFF samples, so all 0xFF means "not written". */
	if (all_erased(in, MOTION_COUNT_LEN)) {
		return -ENOENT;
	}
	if (in[2] != field_crc(in, 2)) {
		return -EILSEQ;
	}
	*count = sys_get_le16(&in[0]);
	return 0;
}

void motion_utc_encode(uint8_t *out, uint32_t utc_s)
{
	sys_put_le32(utc_s, &out[0]);
	out[4] = field_crc(out, 4);
}

int motion_utc_decode(const uint8_t *in, uint32_t *utc_s)
{
	if (all_erased(in, MOTION_UTC_LEN)) {
		return -ENOENT;
	}
	if (in[4] != field_crc(in, 4)) {
		return -EILSEQ;
	}
	*utc_s = sys_get_le32(&in[0]);
	return 0;
}

size_t motion_sample_size(uint8_t sensors)
{
	return 6 * sensor_count(sensors);
}

uint16_t motion_samples_per_sector(uint8_t sensors)
{
	size_t size = motion_sample_size(sensors);

	return size ? (uint16_t)(MOTION_DATA_SIZE / size) : 0;
}

bool motion_sample_is_erased(const uint8_t *sample, size_t len)
{
	return all_erased(sample, len);
}

int64_t motion_sample_time_ns(const struct motion_sector *sec, uint32_t n)
{
	return (int64_t)sec->clock_s * 1000000000 +
	       ((int64_t)sec->clock_frac * 1000000000) / 65536 +
	       (int64_t)n * sec->period_ns;
}

float motion_acc_si(int16_t raw, uint8_t range_code)
{
	float mg_per_lsb;

	switch (range_code) {
	case 0:
		mg_per_lsb = 0.061f;
		break;
	case 2:
		mg_per_lsb = 0.122f;
		break;
	case 3:
		mg_per_lsb = 0.244f;
		break;
	case 1:
		mg_per_lsb = 0.488f;
		break;
	default:
		return NAN;
	}
	return (float)raw * mg_per_lsb / 1000.0f * 9.81f;
}

float motion_gyr_si(int16_t raw, uint8_t range_code)
{
	float mdps_per_lsb;

	switch (range_code) {
	case 2:
		mdps_per_lsb = 4.375f;
		break;
	case 0:
		mdps_per_lsb = 8.75f;
		break;
	case 4:
		mdps_per_lsb = 17.5f;
		break;
	case 8:
		mdps_per_lsb = 35.0f;
		break;
	case 0x0C:
		mdps_per_lsb = 70.0f;
		break;
	case 1:
		mdps_per_lsb = 140.0f;
		break;
	default:
		return NAN;
	}
	return (float)raw * mdps_per_lsb / 1000.0f;
}

size_t motion_sample_export(uint8_t *out, float t_s, const struct motion_sector *sec,
			    const uint8_t *raw)
{
	uint8_t *pos = out;

	pos = put_float(pos, t_s);

	if (sec->sensors & MOTION_SENSOR_ACC) {
		for (int i = 0; i < 3; i++) {
			int16_t v = (int16_t)sys_get_le16(&raw[2 * i]);

			pos = put_float(pos, motion_acc_si(v, sec->range_acc));
		}
		/* gyro follows the acceleration values */
		raw += 6;
	}
	if (sec->sensors & MOTION_SENSOR_GYR) {
		for (int i = 0; i < 3; i++) {
			int16_t v = (int16_t)sys_get_le16(&raw[2 * i]);

			pos = put_float(pos, motion_gyr_si(v, sec->range_gyr));
		}
	}
	return (size_t)(pos - out);
}

size_t motion_export_size(uint8_t sensors)
{
	return 4 + 12 * sensor_count(sensors);
}
