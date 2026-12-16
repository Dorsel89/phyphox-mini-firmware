/*
 * GATT server: the phyphox:mini services.
 *
 * Sensor service (cddf1100)
 *   per sensor one data characteristic (notify) and one configuration
 *   characteristic (read/write), plus datalog, device info and settings.
 * Run control service (cddf0001, the UUID phyphox expects)
 *   event characteristic cddf0004 that phyphox writes on start/stop.
 *
 * The write handlers contain no logic. They check the value, publish it on
 * a zbus channel and return; the module in charge does the rest in its own
 * thread. Notifications take the opposite way: the sensors publish finished
 * packets on sensor_data_chan and this file sends them.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

#include <app_version.h>

#include "app/app_time.h"
#include "ble/ble.h"
#include "ble/ble_internal.h"
#include "datalog/datalog.h"
#include "events/events.h"
#include "sensors/sensor_common.h"

LOG_MODULE_DECLARE(ble, CONFIG_PHYFOB_BLE_LOG_LEVEL);

/* --- UUIDs ---------------------------------------------------------------
 * The characteristic UUIDs are those of firmware v1; the phyphox experiments
 * address them directly. Only the UUID of the sensor service is new: in v1
 * it was cddf1001, the same as the accelerometer data characteristic.
 */
static const struct bt_uuid_128 uuid_sensor_svc = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1100));
static const struct bt_uuid_128 uuid_run_svc = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf0001));
static const struct bt_uuid_128 uuid_run_ctrl = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf0004));

static const struct bt_uuid_128 uuid_stream[STREAM_COUNT] = {
	[STREAM_BMP581] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1007)),
	[STREAM_LSM6DSR_ACC] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1001)),
	[STREAM_LSM6DSR_GYR] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1000)),
	[STREAM_HDC1080] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1005)),
	[STREAM_STCC4] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf100b)),
	[STREAM_DATALOG] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1010)),
};

static const struct bt_uuid_128 uuid_cfg[SENSOR_ID_COUNT] = {
	[SENSOR_ID_BMP581] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1008)),
	[SENSOR_ID_LSM6DSR] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1002)),
	[SENSOR_ID_HDC1080] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1006)),
	[SENSOR_ID_STCC4] = BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf100c)),
};

static const struct bt_uuid_128 uuid_datalog_cfg =
	BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1011));
static const struct bt_uuid_128 uuid_device_info =
	BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1021));
static const struct bt_uuid_128 uuid_device_settings =
	BT_UUID_INIT_128(PHYFOB_UUID_ENCODE(0xcddf1022));

/* --- flow control --------------------------------------------------------
 * tx_slots counts the notifications that may still be handed to the stack.
 * A slot is returned when the stack reports the packet as sent.
 */
static K_SEM_DEFINE(tx_slots, CONFIG_PHYFOB_BLE_TX_IN_FLIGHT, CONFIG_PHYFOB_BLE_TX_IN_FLIGHT);
static atomic_t dropped;

static const struct bt_gatt_attr *stream_attr[STREAM_COUNT];

/* --- sensor configuration characteristics -------------------------------- */

static ssize_t cfg_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			uint16_t len, uint16_t offset)
{
	const struct phyfob_sensor *sensor = phyfob_sensor_get((enum sensor_id)(uintptr_t)attr->user_data);
	uint8_t cfg[PHYFOB_CFG_MAX_LEN];
	size_t cfg_len;

	if (sensor == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
	}
	cfg_len = phyfob_sensor_get_config(sensor, cfg, sizeof(cfg));
	return bt_gatt_attr_read(conn, attr, buf, len, offset, cfg, cfg_len);
}

static ssize_t cfg_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			 uint16_t len, uint16_t offset, uint8_t flags)
{
	const struct phyfob_sensor *sensor = phyfob_sensor_get((enum sensor_id)(uintptr_t)attr->user_data);
	struct sensor_cfg_msg msg;
	int err;

	if (sensor == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
	}

	err = phyfob_sensor_merge_config(sensor, buf, len, offset, &msg);
	if (err == -EFBIG) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (err != 0) {
		/* v1 silently accepted anything, e.g. more samples per packet
		 * than its buffer could hold. */
		LOG_WRN("%s: configuration rejected", sensor->name);
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}

	if (zbus_chan_pub(&sensor_cfg_chan, &msg, PHYFOB_PUB_TIMEOUT) != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	return len;
}

/* --- run control ---------------------------------------------------------- */

static ssize_t run_ctrl_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			      const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	/* phyphox writes the event type followed by two time stamps: the
	 * experiment time and the wall-clock time. A script may send the first
	 * byte alone. */
	if (offset == 0 && len >= 1) {
		struct run_req_msg msg = {.cmd = ((const uint8_t *)buf)[0]};
		struct time_sync_msg sync = {.uptime_ticks = k_uptime_ticks()};

		LOG_HEXDUMP_DBG(buf, len, "event");
		/* The time goes first: whoever reacts to the event may need it. */
		if (app_time_utc_from_event(buf, len, &sync.utc_ms)) {
			(void)zbus_chan_pub(&time_sync_chan, &sync, PHYFOB_PUB_TIMEOUT);
		}
		(void)zbus_chan_pub(&run_req_chan, &msg, PHYFOB_PUB_TIMEOUT);
	}
	return len;
}

/* --- datalog control -------------------------------------------------------
 * Write: command frame (cmd, mask, param lo, param hi), for 0x05 followed by
 *        odr, acc range, gyro range.
 * Read:  the state, DATALOG_STATE_LEN bytes (datalog_state_encode()).
 */

static ssize_t datalog_cfg_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset)
{
	struct datalog_state state;
	uint8_t value[DATALOG_STATE_LEN];

	datalog_get_state(&state);
	datalog_state_encode(value, &state);

	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static ssize_t datalog_cfg_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				 const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	/* Bytes a client leaves out keep the value of its previous write, as
	 * in v1. The command in byte 0 triggers the action. */
	static uint8_t frame[DATALOG_CMD_MAX_LEN];
	struct datalog_cmd_msg msg;

	if (offset + len > sizeof(frame)) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	memcpy(&frame[offset], buf, len);
	if (offset != 0) {
		return len;
	}

	msg.cmd = frame[0];
	msg.mask = frame[1];
	msg.param = sys_get_le16(&frame[2]);
	msg.odr = frame[4];
	msg.range_acc = frame[5];
	msg.range_gyr = frame[6];

	if (datalog_validate_cmd(&msg) != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	(void)zbus_chan_pub(&datalog_cmd_chan, &msg, PHYFOB_PUB_TIMEOUT);
	return len;
}

/* --- device info and settings --------------------------------------------- */

static ssize_t device_info_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset)
{
	uint8_t value[8] = {
		PHYFOB_PROTOCOL_VERSION,
		APP_VERSION_MAJOR,
		APP_VERSION_MINOR,
		APP_PATCHLEVEL,
	};

	/* Lets a test script check that no live data was lost. */
	sys_put_le32(ble_gatt_dropped(), &value[4]);
	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static ssize_t device_settings_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				     const void *buf, uint16_t len, uint16_t offset,
				     uint8_t flags)
{
	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (ble_device_settings_write(buf, len) != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	return len;
}

/* --- attribute table -------------------------------------------------------
 * A new sensor needs a DATA_CHRC() and a CFG_CHRC() line here, plus its
 * entries in the UUID tables above.
 */

#define DATA_CHRC(_stream)                                                              \
	BT_GATT_CHARACTERISTIC(&uuid_stream[_stream].uuid, BT_GATT_CHRC_NOTIFY,         \
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),                    \
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE)

#define CFG_CHRC(_sensor)                                                               \
	BT_GATT_CHARACTERISTIC(&uuid_cfg[_sensor].uuid,                                 \
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,                  \
			       BT_GATT_PERM_READ | BT_GATT_PERM_WRITE, cfg_read,        \
			       cfg_write, (void *)_sensor)

BT_GATT_SERVICE_DEFINE(phyfob_svc,
	BT_GATT_PRIMARY_SERVICE(&uuid_sensor_svc),

	DATA_CHRC(STREAM_BMP581),
	CFG_CHRC(SENSOR_ID_BMP581),

	DATA_CHRC(STREAM_LSM6DSR_GYR),
	DATA_CHRC(STREAM_LSM6DSR_ACC),
	CFG_CHRC(SENSOR_ID_LSM6DSR),

	DATA_CHRC(STREAM_HDC1080),
	CFG_CHRC(SENSOR_ID_HDC1080),

	DATA_CHRC(STREAM_STCC4),
	CFG_CHRC(SENSOR_ID_STCC4),

	DATA_CHRC(STREAM_DATALOG),
	BT_GATT_CHARACTERISTIC(&uuid_datalog_cfg.uuid,
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_READ | BT_GATT_PERM_WRITE,
			       datalog_cfg_read, datalog_cfg_write, NULL),

	BT_GATT_CHARACTERISTIC(&uuid_device_info.uuid, BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ, device_info_read, NULL, NULL),
	BT_GATT_CHARACTERISTIC(&uuid_device_settings.uuid, BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE, NULL, device_settings_write, NULL),
);

BT_GATT_SERVICE_DEFINE(phyfob_run_svc,
	BT_GATT_PRIMARY_SERVICE(&uuid_run_svc),
	/* Properties as in v1, including the (unused) notify. */
	BT_GATT_CHARACTERISTIC(&uuid_run_ctrl.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_WRITE, NULL, run_ctrl_write, NULL),
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

/* --- notifications -------------------------------------------------------- */

static void notify_sent(struct bt_conn *conn, void *user_data)
{
	k_sem_give(&tx_slots);
}

static const struct bt_gatt_attr *stream_to_attr(enum data_stream stream)
{
	/* Looked up once: the position in the table depends on the macros
	 * above, the UUID does not. */
	if (stream_attr[stream] == NULL) {
		stream_attr[stream] = bt_gatt_find_by_uuid(phyfob_svc.attrs, phyfob_svc.attr_count,
							   &uuid_stream[stream].uuid);
	}
	return stream_attr[stream];
}

int ble_gatt_notify(enum data_stream stream, const void *data, uint16_t len,
		    k_timeout_t timeout)
{
	struct bt_gatt_notify_params params = {
		.attr = stream_to_attr(stream),
		.data = data,
		.len = len,
		.func = notify_sent,
	};
	struct bt_conn *conn = ble_conn_ref();
	int err;

	if (conn == NULL) {
		return -ENOTCONN;
	}

	if (k_sem_take(&tx_slots, timeout) != 0) {
		atomic_inc(&dropped);
		bt_conn_unref(conn);
		return -EAGAIN;
	}

	err = bt_gatt_notify_cb(conn, &params);
	if (err != 0) {
		/* Not sent, so notify_sent() will not return the slot. */
		k_sem_give(&tx_slots);
	}
	bt_conn_unref(conn);
	return err;
}

uint32_t ble_gatt_dropped(void)
{
	return (uint32_t)atomic_get(&dropped);
}

void ble_gatt_connected(void)
{
	/* Slots of packets that were still queued when the last connection
	 * ended are handed back by the stack; start from a clean state anyway. */
	k_sem_reset(&tx_slots);
	for (int i = 0; i < CONFIG_PHYFOB_BLE_TX_IN_FLIGHT; i++) {
		k_sem_give(&tx_slots);
	}
	atomic_set(&dropped, 0);
}

static void sensor_data_cb(const struct zbus_channel *chan)
{
	const struct sensor_data_msg *msg = zbus_chan_const_msg(chan);

	(void)ble_gatt_notify(msg->stream, msg->buf, msg->len, K_NO_WAIT);
}

ZBUS_LISTENER_DEFINE(ble_data_lis, sensor_data_cb);
ZBUS_CHAN_ADD_OBS(sensor_data_chan, ble_data_lis, 0);
