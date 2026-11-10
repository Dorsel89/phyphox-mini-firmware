/*
 * Battery: coin cell voltage and an estimate of the remaining charge.
 *
 * The SAADC measures the supply voltage (VDD) directly; the channel is
 * described in the board devicetree (node zephyr,user, io-channels). The
 * result goes out on battery_chan; the Bluetooth module passes it on to the
 * standard Battery Service.
 *
 * When is measured:
 *  - shortly after start-up,
 *  - shortly after a central has connected (the radio is busy then, so the
 *    cell is under load and shows its weaker side),
 *  - every CONFIG_PHYFOB_BATTERY_INTERVAL_MINUTES after that.
 * A measurement is not synchronised with the radio activity, so two readings
 * of the same cell differ by some ten millivolts.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/zbus/zbus.h>

#include "events/events.h"
#include "power/battery_curve.h"

LOG_MODULE_REGISTER(power, CONFIG_PHYFOB_POWER_LOG_LEVEL);

#define FIRST_MEASUREMENT   K_SECONDS(1)
#define AFTER_CONNECT       K_SECONDS(2)
#define MEASUREMENT_PERIOD  K_MINUTES(CONFIG_PHYFOB_BATTERY_INTERVAL_MINUTES)

static const struct adc_dt_spec adc = ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static struct k_work_delayable measure_work;
static bool calibrated;

static int measure_millivolt(uint16_t *millivolt)
{
	int16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
		/* offset calibration of the SAADC, once after start-up */
		.calibrate = !calibrated,
	};
	int32_t mv;
	int err = adc_sequence_init_dt(&adc, &seq);

	if (err == 0) {
		err = adc_read_dt(&adc, &seq);
	}
	if (err != 0) {
		return err;
	}
	calibrated = true;

	/* A single-ended SAADC reading near zero can come out negative. */
	mv = MAX(raw, 0);
	err = adc_raw_to_millivolts_dt(&adc, &mv);
	if (err != 0) {
		return err;
	}
	*millivolt = (uint16_t)CLAMP(mv, 0, UINT16_MAX);
	return 0;
}

static void measure_work_handler(struct k_work *work)
{
	struct battery_msg msg;
	int err;

	k_work_schedule(&measure_work, MEASUREMENT_PERIOD);

	/* No value is better than a made-up one: on error nothing is published
	 * and the Battery Service keeps the last real reading. */
	err = measure_millivolt(&msg.millivolt);
	if (err != 0) {
		LOG_WRN("battery: measurement failed (%d)", err);
		return;
	}
	msg.percent = battery_cr2032_percent(msg.millivolt);
	LOG_INF("battery: %u mV, %u %%", msg.millivolt, msg.percent);

	(void)zbus_chan_pub(&battery_chan, &msg, PHYFOB_PUB_TIMEOUT);
}

static void conn_state_cb(const struct zbus_channel *chan)
{
	static bool was_connected;
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);

	/* The channel also reports changes of interval and MTU; only a new
	 * connection triggers a measurement. */
	if (msg->connected && !was_connected) {
		k_work_reschedule(&measure_work, AFTER_CONNECT);
	}
	was_connected = msg->connected;
}

ZBUS_LISTENER_DEFINE(battery_conn_lis, conn_state_cb);
ZBUS_CHAN_ADD_OBS(conn_state_chan, battery_conn_lis, 2);

static int battery_init(void)
{
	int err;

	k_work_init_delayable(&measure_work, measure_work_handler);

	if (!adc_is_ready_dt(&adc)) {
		LOG_ERR("battery: ADC not ready");
		return -ENODEV;
	}
	err = adc_channel_setup_dt(&adc);
	if (err != 0) {
		LOG_ERR("battery: channel setup failed (%d)", err);
		return err;
	}

	k_work_schedule(&measure_work, FIRST_MEASUREMENT);
	return 0;
}

SYS_INIT(battery_init, APPLICATION, CONFIG_PHYFOB_BATTERY_INIT_PRIORITY);
