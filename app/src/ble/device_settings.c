/*
 * Device settings characteristic (cddf1022) and connection parameters.
 *
 * Commands (byte 0):
 *   0x01  connection parameters: interval min, interval max [1.25 ms],
 *         latency, supervision timeout [10 ms] - one byte each
 *   0x02  custom name, 4 characters in reverse order (v1 format)
 *   0x03  custom name, 1 to 8 characters in normal order; no characters
 *         restores the default name (new in v2)
 *
 * Connection parameters are otherwise chosen automatically from what the
 * enabled sensors need: a short interval only for the high data rates,
 * a relaxed one with peripheral latency for everything else. With latency
 * the radio may sleep through connection events while there is nothing to
 * send, yet data that is ready still leaves at the next event.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ble/ble.h"
#include "ble/ble_internal.h"
#include "events/events.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(ble, CONFIG_PHYFOB_BLE_LOG_LEVEL);

#define CMD_CONN_PARAMS   0x01
#define CMD_NAME_REVERSED 0x02
#define CMD_NAME          0x03

/* The phone picks the parameters of a fresh connection, usually fast ones,
 * which suits service discovery and the first configuration writes. Leave
 * it alone for a while before asking for something slower. */
#define AUTO_DELAY_AFTER_CONNECT K_SECONDS(5)
#define AUTO_DELAY_AFTER_CONFIG  K_SECONDS(1)
/* v1 applied manual parameters 200 ms after the write. */
#define MANUAL_DELAY             K_MSEC(200)

/* interval min/max [1.25 ms], latency, timeout [10 ms] */
static const struct bt_le_conn_param param_fast = BT_LE_CONN_PARAM_INIT(6, 12, 0, 400);
static const struct bt_le_conn_param param_medium = BT_LE_CONN_PARAM_INIT(12, 24, 0, 400);
static const struct bt_le_conn_param param_relaxed = BT_LE_CONN_PARAM_INIT(24, 40, 9, 400);

static struct bt_le_conn_param manual_param;
static bool manual_active;
static struct conn_state_msg link;

static char pending_name[BLE_NAME_SUFFIX_MAX];
static uint8_t pending_name_len;

static void param_work_handler(struct k_work *work);
static void name_work_handler(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(param_work, param_work_handler);
static K_WORK_DEFINE(name_work, name_work_handler);

/* Shortest "longest tolerable interval" over all sensors; 0 = all off. */
static uint16_t required_interval_ms(void)
{
	uint16_t required = 0;

	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		uint8_t cfg[PHYFOB_CFG_MAX_LEN];
		size_t len;
		uint16_t ms;

		if (sensor->ops->max_conn_interval_ms == NULL) {
			continue;
		}
		len = phyfob_sensor_get_config(sensor, cfg, sizeof(cfg));
		ms = sensor->ops->max_conn_interval_ms(cfg, len);
		if (ms != 0 && (required == 0 || ms < required)) {
			required = ms;
		}
	}
	return required;
}

static const struct bt_le_conn_param *pick_param(void)
{
	uint16_t required = required_interval_ms();

	if (manual_active) {
		return &manual_param;
	}
	if (!IS_ENABLED(CONFIG_PHYFOB_BLE_AUTO_CONN_PARAMS)) {
		return NULL;
	}
	if (required != 0 && required <= 15) {
		return &param_fast;
	}
	if (required != 0 && required <= 40) {
		return &param_medium;
	}
	return &param_relaxed;
}

static void param_work_handler(struct k_work *work)
{
	const struct bt_le_conn_param *param = pick_param();
	struct bt_conn *conn = ble_conn_ref();

	ARG_UNUSED(work);

	if (conn == NULL) {
		return;
	}
	if (param != NULL &&
	    (link.interval < param->interval_min || link.interval > param->interval_max ||
	     link.latency != param->latency)) {
		int err = bt_conn_le_param_update(conn, param);

		LOG_INF("requesting interval %u..%u x 1.25 ms, latency %u (%d)",
			param->interval_min, param->interval_max, param->latency, err);
	}
	bt_conn_unref(conn);
}

void ble_conn_params_request(uint16_t interval_min, uint16_t interval_max, uint16_t latency,
			     uint16_t timeout)
{
	manual_param = (struct bt_le_conn_param)BT_LE_CONN_PARAM_INIT(interval_min, interval_max,
								      latency, timeout);
	manual_active = true;
	k_work_reschedule(&param_work, MANUAL_DELAY);
}

static void name_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)ble_name_set_suffix(pending_name, pending_name_len);
}

int ble_device_settings_write(const uint8_t *data, size_t len)
{
	if (len < 1) {
		return -EINVAL;
	}

	switch (data[0]) {
	case CMD_CONN_PARAMS:
		if (len < 5 || data[1] < 6 || data[1] > data[2] || data[4] < 10) {
			return -EINVAL;
		}
		ble_conn_params_request(data[1], data[2], data[3], data[4]);
		return 0;

	case CMD_NAME_REVERSED:
		if (len < 5) {
			return -EINVAL;
		}
		for (int i = 0; i < 4; i++) {
			pending_name[i] = data[4 - i];
		}
		pending_name_len = 4;
		break;

	case CMD_NAME:
		if (len - 1 > BLE_NAME_SUFFIX_MAX) {
			return -EINVAL;
		}
		memcpy(pending_name, &data[1], len - 1);
		pending_name_len = len - 1;
		break;

	default:
		return -EINVAL;
	}

	/* Storing the name writes to flash - not in the Bluetooth thread. */
	k_work_submit(&name_work);
	return 0;
}

/* --- zbus listeners ------------------------------------------------------ */

static void conn_state_cb(const struct zbus_channel *chan)
{
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);
	bool was_connected = link.connected;

	link = *msg;
	if (!msg->connected) {
		manual_active = false;
		(void)k_work_cancel_delayable(&param_work);
	} else if (!was_connected) {
		k_work_reschedule(&param_work, AUTO_DELAY_AFTER_CONNECT);
	}
}

static void sensor_cfg_cb(const struct zbus_channel *chan)
{
	ARG_UNUSED(chan);

	/* Do not shorten the grace period after connecting: phyphox writes
	 * all configurations right then. */
	if (link.connected && !k_work_delayable_is_pending(&param_work)) {
		k_work_reschedule(&param_work, AUTO_DELAY_AFTER_CONFIG);
	}
}

ZBUS_LISTENER_DEFINE(ble_param_conn_lis, conn_state_cb);
ZBUS_LISTENER_DEFINE(ble_param_cfg_lis, sensor_cfg_cb);

ZBUS_CHAN_ADD_OBS(conn_state_chan, ble_param_conn_lis, 1);
/* After the sensor module (priority 0) has stored the new configuration. */
ZBUS_CHAN_ADD_OBS(sensor_cfg_chan, ble_param_cfg_lis, 1);
