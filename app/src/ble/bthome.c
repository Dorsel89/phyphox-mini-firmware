#include "ble/bthome.h"

#include <math.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#define BTHOME_SERVICE_UUID 0xfcd2
/* bit 0 clear = not encrypted, bit 2 clear = sends at regular intervals,
 * bits 5-7 = BTHome version 2 */
#define BTHOME_DEVICE_INFO  0x40

#define BTHOME_ID_PACKET      0x00
#define BTHOME_ID_TEMPERATURE 0x02 /* int16, 0.01 degC */
#define BTHOME_ID_HUMIDITY    0x03 /* uint16, 0.01 % */
#define BTHOME_ID_PRESSURE    0x04 /* uint24, 0.01 hPa */
#define BTHOME_ID_CO2         0x12 /* uint16, 1 ppm */

static int32_t scale(float value, float factor, int32_t min, int32_t max)
{
	if (isnan(value)) {
		return min;
	}
	return CLAMP((int32_t)roundf(value * factor), min, max);
}

size_t bthome_build(uint8_t *buf, uint8_t packet_id, const struct bthome_msg *msg)
{
	uint8_t *pos = buf;
	uint8_t *values;

	sys_put_le16(BTHOME_SERVICE_UUID, pos);
	pos += 2;
	*pos++ = BTHOME_DEVICE_INFO;
	*pos++ = BTHOME_ID_PACKET;
	*pos++ = packet_id;
	values = pos;

	/* Object ids have to appear in ascending order. */
	if (msg->mask & LOG_SENSOR_TEMPERATURE) {
		*pos++ = BTHOME_ID_TEMPERATURE;
		sys_put_le16((uint16_t)scale(msg->temperature_c, 100.0f, INT16_MIN, INT16_MAX),
			     pos);
		pos += 2;
	}
	if (msg->mask & LOG_SENSOR_HUMIDITY) {
		*pos++ = BTHOME_ID_HUMIDITY;
		sys_put_le16((uint16_t)scale(msg->humidity_rh, 100.0f, 0, UINT16_MAX), pos);
		pos += 2;
	}
	if (msg->mask & LOG_SENSOR_PRESSURE) {
		*pos++ = BTHOME_ID_PRESSURE;
		sys_put_le24((uint32_t)scale(msg->pressure_hpa, 100.0f, 0, 0xffffff), pos);
		pos += 3;
	}
	if (msg->mask & LOG_SENSOR_CO2) {
		*pos++ = BTHOME_ID_CO2;
		sys_put_le16((uint16_t)scale(msg->co2_ppm, 1.0f, 0, UINT16_MAX), pos);
		pos += 2;
	}

	/* Nothing but the packet id would only cost the receiver a wake-up. */
	return (pos == values) ? 0 : (size_t)(pos - buf);
}
