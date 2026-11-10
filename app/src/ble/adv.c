/*
 * Advertising. Follows the device state published on app_state_chan:
 *
 *   ADV_IDLE    connectable, 2 s interval (cheap; this is what the coin cell
 *               sees most of its life)
 *   ADV_FAST    connectable, 50 ms interval, right after a disconnect
 *   ADV_BTHOME  connectable, 500 ms interval, payload carries sensor values
 *   otherwise   off (a connection exists)
 *
 * Payloads (31 bytes each):
 *   normal   advertising:   flags, battery service UUID, device name
 *            scan response: MCUmgr SMP service UUID (firmware update)
 *   BTHome   advertising:   flags, BTHome service data
 *            scan response: device name
 * The name does not fit next to the BTHome data. During a burst it moves to
 * the scan response, so phyphox (which scans actively) still finds the
 * device by name; only the SMP UUID is missing for those few seconds.
 */

#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ble/ble_internal.h"
#include "ble/bthome.h"
#include "events/events.h"

LOG_MODULE_DECLARE(ble, CONFIG_PHYFOB_BLE_LOG_LEVEL);

/* Intervals in units of 0.625 ms. */
static const struct bt_le_adv_param param_idle =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, 3200, 3360, NULL);
static const struct bt_le_adv_param param_fast =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, 80, 100, NULL);
/* 500 ms rather than 2 s, so that a scanner which listens only part of the
 * time (e.g. an ESPHome Bluetooth proxy) catches several packets of a burst. */
static const struct bt_le_adv_param param_bthome =
	BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, 800, 880, NULL);

static const uint8_t ad_flags[] = {BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR};
static const uint8_t ad_bas_uuid[] = {BT_UUID_16_ENCODE(BT_UUID_BAS_VAL)};
static const uint8_t ad_smp_uuid[] = {
	BT_UUID_128_ENCODE(0x8d53dc1d, 0x1db7, 0x4cd3, 0x868b, 0x8a527460aa84)};

/* BTHome service data, rebuilt for every burst. */
static struct k_spinlock bthome_lock;
static uint8_t bthome_data[BTHOME_MAX_LEN];
static uint8_t bthome_len;
static uint8_t bthome_packet_id;

static enum app_state requested = APP_STATE_BOOT;

static void adv_work_handler(struct k_work *work);
static K_WORK_DEFINE(adv_work, adv_work_handler);

static void adv_work_handler(struct k_work *work)
{
	enum app_state state = requested;
	const char *name = bt_get_name();
	struct bt_data name_ad = BT_DATA(BT_DATA_NAME_COMPLETE, name, strlen(name));
	uint8_t svc_data[BTHOME_MAX_LEN];
	uint8_t svc_len;
	int err;

	ARG_UNUSED(work);

	(void)bt_le_adv_stop();

	if (state == APP_STATE_ADV_BTHOME) {
		k_spinlock_key_t key = k_spin_lock(&bthome_lock);

		svc_len = bthome_len;
		memcpy(svc_data, bthome_data, svc_len);
		k_spin_unlock(&bthome_lock, key);

		if (svc_len == 0) {
			state = APP_STATE_ADV_IDLE;
		}
	}

	if (state == APP_STATE_ADV_BTHOME) {
		const struct bt_data ad[] = {
			BT_DATA(BT_DATA_FLAGS, ad_flags, sizeof(ad_flags)),
			BT_DATA(BT_DATA_SVC_DATA16, svc_data, svc_len),
		};

		err = bt_le_adv_start(&param_bthome, ad, ARRAY_SIZE(ad), &name_ad, 1);
	} else if (state == APP_STATE_ADV_IDLE || state == APP_STATE_ADV_FAST) {
		const struct bt_data ad[] = {
			BT_DATA(BT_DATA_FLAGS, ad_flags, sizeof(ad_flags)),
			BT_DATA(BT_DATA_UUID16_ALL, ad_bas_uuid, sizeof(ad_bas_uuid)),
			name_ad,
		};
		const struct bt_data sd[] = {
			BT_DATA(BT_DATA_UUID128_ALL, ad_smp_uuid, sizeof(ad_smp_uuid)),
		};
		/* Only announce the update service where it exists: a build
		 * without bootloader has none. */
		size_t sd_len = IS_ENABLED(CONFIG_MCUMGR_TRANSPORT_BT) ? ARRAY_SIZE(sd) : 0;

		err = bt_le_adv_start(state == APP_STATE_ADV_FAST ? &param_fast : &param_idle,
				      ad, ARRAY_SIZE(ad), sd_len ? sd : NULL, sd_len);
	} else {
		return; /* connected: nothing to advertise */
	}

	if (err != 0) {
		LOG_ERR("advertising start failed in state %d (%d)", state, err);
	}
}

static void app_state_cb(const struct zbus_channel *chan)
{
	const struct app_state_msg *msg = zbus_chan_const_msg(chan);

	requested = msg->state;
	/* bt_le_adv_start() may block; never call it from a listener. */
	k_work_submit(&adv_work);
}

static void bthome_cb(const struct zbus_channel *chan)
{
	const struct bthome_msg *msg = zbus_chan_const_msg(chan);
	uint8_t buf[BTHOME_MAX_LEN];
	size_t len = bthome_build(buf, bthome_packet_id, msg);
	k_spinlock_key_t key = k_spin_lock(&bthome_lock);

	memcpy(bthome_data, buf, len);
	bthome_len = len;
	k_spin_unlock(&bthome_lock, key);

	if (len != 0) {
		bthome_packet_id++;
	}
}

ZBUS_LISTENER_DEFINE(ble_adv_state_lis, app_state_cb);
ZBUS_LISTENER_DEFINE(ble_adv_bthome_lis, bthome_cb);

ZBUS_CHAN_ADD_OBS(app_state_chan, ble_adv_state_lis, 0);
/* Before the state machine (priority 1) reacts to the same message. */
ZBUS_CHAN_ADD_OBS(bthome_chan, ble_adv_bthome_lis, 0);
