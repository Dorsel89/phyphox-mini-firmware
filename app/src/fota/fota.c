/*
 * Firmware update over Bluetooth.
 *
 * The transfer itself is done by Zephyr: the MCUmgr subsystem offers the
 * SMP service, through which a phone or PC writes a new image into the
 * second slot (external flash). After a reset the bootloader MCUboot swaps
 * the two slots and starts the new image "on trial". This module adds the
 * two decisions that are specific to the phyphox:mini:
 *
 *  1. Self test. A new image has to confirm itself; otherwise MCUboot swaps
 *     back to the previous image at the next reset. It is confirmed once
 *     Bluetooth runs (the state machine has left BOOT, so the device can be
 *     reached for another update) and, with
 *     CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS, every sensor has answered.
 *
 *  2. When an upload is allowed. Not during a measurement (flash writes and
 *     the extra radio traffic would disturb it) and not with a nearly empty
 *     battery (the board would reset in the middle).
 */

#include <errno.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/zbus/zbus.h>

#include "events/events.h"
#include "sensors/sensor_common.h"

LOG_MODULE_REGISTER(fota, CONFIG_PHYFOB_FOTA_LOG_LEVEL);

/* How long the self test waits for the sensors to finish their start-up. */
#define SENSOR_WAIT_STEP  K_SECONDS(1)
#define SENSOR_WAIT_STEPS 30

/* --- self test ----------------------------------------------------------- */

static void confirm_work_handler(struct k_work *work);

/* Defined statically: the state machine may leave BOOT before fota_init()
 * has run. */
static K_WORK_DELAYABLE_DEFINE(confirm_work, confirm_work_handler);
static uint8_t sensor_waits;
static bool self_test_done;

static void confirm_work_handler(struct k_work *work)
{
	int err;

	ARG_UNUSED(work);

	if (IS_ENABLED(CONFIG_PHYFOB_FOTA_TEST_NEVER_CONFIRM)) {
		LOG_WRN("test build: image is not confirmed");
		return;
	}

	if (IS_ENABLED(CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS)) {
		int status = phyfob_sensor_init_status();

		if (status == -EAGAIN && sensor_waits++ < SENSOR_WAIT_STEPS) {
			k_work_schedule(&confirm_work, SENSOR_WAIT_STEP);
			return;
		}
		if (status != 0) {
			LOG_ERR("self test failed (sensors: %d); image stays unconfirmed "
				"and is replaced by the previous one at the next reset",
				status);
			return;
		}
	}

	err = boot_write_img_confirmed();
	if (err != 0) {
		LOG_ERR("confirming the image failed (%d)", err);
	} else {
		LOG_INF("new image confirmed");
	}
}

static void app_state_cb(const struct zbus_channel *chan)
{
	const struct app_state_msg *msg = zbus_chan_const_msg(chan);

	/* Leaving BOOT means: Bluetooth is up and advertising was requested.
	 * The check itself touches the flash, so it runs on the system work
	 * queue, not here in the thread of the publisher. */
	if (msg->state == APP_STATE_BOOT || self_test_done) {
		return;
	}
	self_test_done = true;

	if (!boot_is_img_confirmed()) {
		k_work_schedule(&confirm_work, K_NO_WAIT);
	}
}

ZBUS_LISTENER_DEFINE(fota_state_lis, app_state_cb);
ZBUS_CHAN_ADD_OBS(app_state_chan, fota_state_lis, 3);

/* --- gate for uploads ---------------------------------------------------- */

static enum mgmt_cb_return upload_cb(uint32_t event, enum mgmt_cb_return prev_status,
				     int32_t *rc, uint16_t *group, bool *abort_more, void *data,
				     size_t data_size)
{
	const struct img_mgmt_upload_check *check = data;
	struct app_state_msg state;

	ARG_UNUSED(prev_status);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);

	if (event != MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK || data_size != sizeof(*check)) {
		return MGMT_CB_OK;
	}

	/* Checked for every chunk: a measurement that starts in the middle of
	 * an upload stops the upload. It can be resumed afterwards. */
	if (zbus_chan_read(&app_state_chan, &state, K_MSEC(10)) == 0 &&
	    state.state == APP_STATE_MEASURING) {
		*rc = MGMT_ERR_EBUSY;
		return MGMT_CB_ERROR_RC;
	}

	/* Checked for the first chunk only: the voltage sags during the
	 * upload itself, which must not abort an update half way. A reading
	 * of 0 mV means "not measured yet". */
	if (CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV > 0 && check->req->off == 0) {
		struct battery_msg battery;

		if (zbus_chan_read(&battery_chan, &battery, K_MSEC(10)) == 0 &&
		    battery.millivolt != 0 &&
		    battery.millivolt < CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV) {
			LOG_WRN("upload refused: battery at %u mV", battery.millivolt);
			*rc = MGMT_ERR_EBADSTATE;
			return MGMT_CB_ERROR_RC;
		}
	}

	return MGMT_CB_OK;
}

static struct mgmt_callback upload_callback = {
	.callback = upload_cb,
	.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK,
};

static int fota_init(void)
{
	mgmt_callback_register(&upload_callback);
	return 0;
}

SYS_INIT(fota_init, APPLICATION, CONFIG_PHYFOB_FOTA_INIT_PRIORITY);
