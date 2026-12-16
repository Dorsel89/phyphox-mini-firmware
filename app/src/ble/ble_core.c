/*
 * Bluetooth start-up and connection handling.
 *
 * This file turns the callbacks of the Bluetooth stack into messages on
 * conn_state_chan. Everything else in the firmware reacts to those.
 */

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ble/ble.h"
#include "ble/ble_internal.h"
#include "events/events.h"

LOG_MODULE_REGISTER(ble, CONFIG_PHYFOB_BLE_LOG_LEVEL);

static struct k_spinlock conn_lock;
static struct bt_conn *current_conn;
static struct conn_state_msg link;
/* A connection (or an attempt) has ended and "not connected" still has to be
 * published, see recycled(). */
static bool link_down_pending;

struct bt_conn *ble_conn_ref(void)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	struct bt_conn *conn = current_conn ? bt_conn_ref(current_conn) : NULL;

	k_spin_unlock(&conn_lock, key);
	return conn;
}

static void publish_link(void)
{
	(void)zbus_chan_pub(&conn_state_chan, &link, PHYFOB_PUB_TIMEOUT);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;
	const struct bt_conn_le_phy_param phy = {
		.options = BT_CONN_LE_PHY_OPT_NONE,
		.pref_tx_phy = BT_GAP_LE_PHY_2M,
		.pref_rx_phy = BT_GAP_LE_PHY_2M,
	};

	if (err != 0) {
		/* No connection. recycled() follows and restarts advertising. */
		LOG_WRN("connection failed (0x%02x)", err);
		link_down_pending = true;
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&conn_lock);

	current_conn = bt_conn_ref(conn);
	k_spin_unlock(&conn_lock, key);

	if (bt_conn_get_info(conn, &info) == 0) {
		link.interval = info.le.interval_us / 1250U;
		link.latency = info.le.latency;
		link.timeout = info.le.timeout;
	}
	link.mtu = bt_gatt_get_mtu(conn);
	link.connected = true;

	/* 2 Mbit/s halves the air time of every packet. */
	(void)bt_conn_le_phy_update(conn, &phy);

	ble_gatt_connected();
	LOG_INF("connected, interval %u x 1.25 ms", link.interval);
	publish_link();
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	struct bt_conn *old = current_conn;

	current_conn = NULL;
	k_spin_unlock(&conn_lock, key);

	if (old != NULL) {
		bt_conn_unref(old);
	}
	link = (struct conn_state_msg){.connected = false};
	link_down_pending = true;
	LOG_INF("disconnected (0x%02x)", reason);
	/* Not published yet: advertising can only be restarted once the
	 * connection object is free again, which recycled() reports. */
}

/* Called whenever the stack frees a connection object. That also happens
 * when connectable advertising is stopped (it holds an object for the
 * connection to come), so only react after a connection has really ended.
 * Publishing on every call made the state machine restart advertising, which
 * stops it first, which ends up here again: an endless loop without a single
 * advertising packet (seen on the board, 10 s after a disconnect). */
static void recycled(void)
{
	if (link_down_pending) {
		link_down_pending = false;
		publish_link();
	}
}

static void le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
			     uint16_t timeout)
{
	link.interval = interval;
	link.latency = latency;
	link.timeout = timeout;
	LOG_INF("interval %u x 1.25 ms, latency %u, timeout %u x 10 ms", interval, latency,
		timeout);
	publish_link();
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
	.le_param_updated = le_param_updated,
};

static void att_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx)
{
	link.mtu = MIN(tx, rx);
	LOG_INF("MTU %u", link.mtu);
	publish_link();
}

static struct bt_gatt_cb gatt_callbacks = {
	.att_mtu_updated = att_mtu_updated,
};

uint16_t ble_gatt_max_payload(void)
{
	uint16_t mtu = link.connected ? link.mtu : 0;

	return (mtu > 3) ? mtu - 3 : 0;
}

/* --- battery level -> standard Battery Service --------------------------- */

static void battery_cb(const struct zbus_channel *chan)
{
	const struct battery_msg *msg = zbus_chan_const_msg(chan);

	(void)bt_bas_set_battery_level(msg->percent);
}

ZBUS_LISTENER_DEFINE(ble_battery_lis, battery_cb);
ZBUS_CHAN_ADD_OBS(battery_chan, ble_battery_lis, 0);

/* --- start-up ------------------------------------------------------------ */

static int ble_init(void)
{
	int err = bt_enable(NULL);

	if (err != 0) {
		LOG_ERR("bt_enable failed (%d)", err);
		return err;
	}

	bt_gatt_cb_register(&gatt_callbacks);
	ble_name_apply();

	/* "Not connected" doubles as "Bluetooth is ready": the state machine
	 * leaves BOOT and advertising starts. */
	publish_link();
	return 0;
}

SYS_INIT(ble_init, APPLICATION, CONFIG_PHYFOB_BLE_INIT_PRIORITY);
