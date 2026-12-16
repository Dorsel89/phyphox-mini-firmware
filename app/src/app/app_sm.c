/*
 * Device state machine (Zephyr State Machine Framework, SMF).
 *
 *                 +------------------- ADVERTISING -------------------+
 *   BOOT -------> | ADV_IDLE <--timeout-- ADV_FAST                    |
 *    BT ready     |    |  ^                  ^                        |
 *                 |    |  +--timeout/off--+  |                        |
 *                 |    +--BTHome values-> ADV_BTHOME                  |
 *                 +------|-------------------|------------------------+
 *              connected |                   | disconnected
 *                 +------v-------------------|------- LINK -----------+
 *                 | CONNECTED --start (0x01)--> MEASURING             |
 *                 |           <--clear (0x02)--                       |
 *                 +---------------------------------------------------+
 *
 * Events only arrive over zbus (conn_state_chan, run_req_chan, bthome_chan)
 * plus one internal timeout. The listeners merely queue them; the state
 * machine itself runs on the system work queue, one event at a time.
 *
 * The state machine tells the rest of the firmware what to do by publishing
 * app_state_chan (advertising follows it) and run_ctrl_chan (the sensors and
 * the GATT layer follow it).
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/smf.h>

#include "app/app_time.h"
#include "events/events.h"

LOG_MODULE_REGISTER(app_sm, CONFIG_PHYFOB_APP_LOG_LEVEL);

enum app_evt_type {
	EVT_LINK_UP,
	EVT_LINK_DOWN, /* also sent once when Bluetooth is ready */
	EVT_RUN_REQ,
	EVT_BTHOME,    /* arg: 1 = new values to broadcast, 0 = stop */
	EVT_TIMEOUT,
};

struct app_evt {
	uint8_t type;
	uint8_t arg;
};

enum {
	S_BOOT,
	S_ADVERTISING,
	S_ADV_IDLE,
	S_ADV_FAST,
	S_ADV_BTHOME,
	S_LINK,
	S_CONNECTED,
	S_MEASURING,
};

static const struct smf_state states[];

static struct {
	struct smf_ctx ctx; /* must be the first member */
	struct app_evt evt;
} sm;

K_MSGQ_DEFINE(evt_q, sizeof(struct app_evt), 8, 1);

static void sm_work_handler(struct k_work *work);
static void timeout_handler(struct k_work *work);

static K_WORK_DEFINE(sm_work, sm_work_handler);
static K_WORK_DELAYABLE_DEFINE(timeout_work, timeout_handler);

static void post(uint8_t type, uint8_t arg)
{
	struct app_evt evt = {.type = type, .arg = arg};

	if (k_msgq_put(&evt_q, &evt, K_NO_WAIT) != 0) {
		LOG_ERR("event queue full, event %u lost", type);
		return;
	}
	k_work_submit(&sm_work);
}

static void timeout_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	post(EVT_TIMEOUT, 0);
}

static void publish_state(enum app_state state)
{
	struct app_state_msg msg = {.state = state};

	LOG_INF("state %d", state);
	(void)zbus_chan_pub(&app_state_chan, &msg, PHYFOB_PUB_TIMEOUT);
}

static void publish_run(bool running, int64_t t0_ticks)
{
	struct run_ctrl_msg msg = {.running = running, .t0_ticks = t0_ticks};

	(void)zbus_chan_pub(&run_ctrl_chan, &msg, PHYFOB_PUB_TIMEOUT);
}

/* --- BOOT: wait for the Bluetooth stack ---------------------------------- */

static enum smf_state_result boot_run(void *obj)
{
	if (sm.evt.type == EVT_LINK_DOWN) {
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_IDLE]);
	}
	return SMF_EVENT_HANDLED;
}

/* --- ADVERTISING (parent of the three advertising states) ---------------- */

static enum smf_state_result advertising_run(void *obj)
{
	switch (sm.evt.type) {
	case EVT_LINK_UP:
		smf_set_state(SMF_CTX(&sm), &states[S_CONNECTED]);
		break;
	case EVT_LINK_DOWN:
		/* A connection attempt failed. The stack has stopped
		 * advertising for it, so start over. */
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_FAST]);
		break;
	default:
		break;
	}
	return SMF_EVENT_HANDLED;
}

static void adv_idle_entry(void *obj)
{
	publish_state(APP_STATE_ADV_IDLE);
}

static enum smf_state_result adv_idle_run(void *obj)
{
	if (sm.evt.type == EVT_BTHOME && sm.evt.arg != 0) {
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_BTHOME]);
		return SMF_EVENT_HANDLED;
	}
	return SMF_EVENT_PROPAGATE;
}

/* Fast advertising for a short while after a disconnect, so that a phone
 * that wants to reconnect finds the device at once. */
static void adv_fast_entry(void *obj)
{
	publish_state(APP_STATE_ADV_FAST);
	k_work_reschedule(&timeout_work, K_SECONDS(CONFIG_PHYFOB_ADV_FAST_SECONDS));
}

static enum smf_state_result adv_fast_run(void *obj)
{
	if (sm.evt.type == EVT_TIMEOUT) {
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_IDLE]);
		return SMF_EVENT_HANDLED;
	}
	/* BTHome values arriving now are skipped: a burst would cut the
	 * reconnect window short. The next datalog record brings new ones. */
	return SMF_EVENT_PROPAGATE;
}

/* BTHome burst: the advertising payload carries sensor values for a few
 * seconds after every datalog record. */
static void adv_bthome_entry(void *obj)
{
	publish_state(APP_STATE_ADV_BTHOME);
	k_work_reschedule(&timeout_work, K_SECONDS(CONFIG_PHYFOB_BTHOME_BURST_SECONDS));
}

static enum smf_state_result adv_bthome_run(void *obj)
{
	switch (sm.evt.type) {
	case EVT_TIMEOUT:
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_IDLE]);
		return SMF_EVENT_HANDLED;
	case EVT_BTHOME:
		/* New values restart the burst, "off" ends it. */
		smf_set_state(SMF_CTX(&sm), sm.evt.arg ? &states[S_ADV_BTHOME]
						       : &states[S_ADV_IDLE]);
		return SMF_EVENT_HANDLED;
	default:
		return SMF_EVENT_PROPAGATE;
	}
}

static void adv_timed_exit(void *obj)
{
	(void)k_work_cancel_delayable(&timeout_work);
}

/* --- LINK (parent of CONNECTED and MEASURING) ---------------------------- */

static enum smf_state_result link_run(void *obj)
{
	if (sm.evt.type == EVT_LINK_DOWN) {
		smf_set_state(SMF_CTX(&sm), &states[S_ADV_FAST]);
	}
	return SMF_EVENT_HANDLED;
}

static void connected_entry(void *obj)
{
	publish_state(APP_STATE_CONNECTED);
}

static enum smf_state_result connected_run(void *obj)
{
	if (sm.evt.type == EVT_RUN_REQ && sm.evt.arg == RUN_CMD_START) {
		smf_set_state(SMF_CTX(&sm), &states[S_MEASURING]);
		return SMF_EVENT_HANDLED;
	}
	return SMF_EVENT_PROPAGATE;
}

static void measuring_entry(void *obj)
{
	int64_t t0 = k_uptime_ticks();

	app_time_set_t0(t0);
	publish_state(APP_STATE_MEASURING);
	publish_run(true, t0);
}

static enum smf_state_result measuring_run(void *obj)
{
	/* As in v1 only "clear" ends a measurement. A second "start" is
	 * ignored, so time zero stays where it is until then. */
	if (sm.evt.type == EVT_RUN_REQ && sm.evt.arg == RUN_CMD_CLEAR) {
		smf_set_state(SMF_CTX(&sm), &states[S_CONNECTED]);
		return SMF_EVENT_HANDLED;
	}
	return SMF_EVENT_PROPAGATE;
}

/* Also runs when the link drops in the middle of a measurement. */
static void measuring_exit(void *obj)
{
	publish_run(false, app_time_get_t0());
}

static const struct smf_state states[] = {
	[S_BOOT] = SMF_CREATE_STATE(NULL, boot_run, NULL, NULL, NULL),
	[S_ADVERTISING] = SMF_CREATE_STATE(NULL, advertising_run, NULL, NULL, NULL),
	[S_ADV_IDLE] = SMF_CREATE_STATE(adv_idle_entry, adv_idle_run, NULL,
					&states[S_ADVERTISING], NULL),
	[S_ADV_FAST] = SMF_CREATE_STATE(adv_fast_entry, adv_fast_run, adv_timed_exit,
					&states[S_ADVERTISING], NULL),
	[S_ADV_BTHOME] = SMF_CREATE_STATE(adv_bthome_entry, adv_bthome_run, adv_timed_exit,
					  &states[S_ADVERTISING], NULL),
	[S_LINK] = SMF_CREATE_STATE(NULL, link_run, NULL, NULL, NULL),
	[S_CONNECTED] = SMF_CREATE_STATE(connected_entry, connected_run, NULL,
					 &states[S_LINK], NULL),
	[S_MEASURING] = SMF_CREATE_STATE(measuring_entry, measuring_run, measuring_exit,
					 &states[S_LINK], NULL),
};

static void sm_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	while (k_msgq_get(&evt_q, &sm.evt, K_NO_WAIT) == 0) {
		(void)smf_run_state(SMF_CTX(&sm));
	}
}

/* --- zbus listeners: translate messages into events ---------------------- */

static void conn_state_cb(const struct zbus_channel *chan)
{
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);
	static bool was_connected;

	/* The channel is also published when only the connection parameters
	 * change; the state machine cares about up and down only. The very
	 * first "down" doubles as "Bluetooth is ready". */
	if (msg->connected && !was_connected) {
		post(EVT_LINK_UP, 0);
	} else if (!msg->connected) {
		post(EVT_LINK_DOWN, 0);
	}
	was_connected = msg->connected;
}

static void run_req_cb(const struct zbus_channel *chan)
{
	const struct run_req_msg *msg = zbus_chan_const_msg(chan);

	post(EVT_RUN_REQ, msg->cmd);
}

static void bthome_cb(const struct zbus_channel *chan)
{
	const struct bthome_msg *msg = zbus_chan_const_msg(chan);

	post(EVT_BTHOME, msg->mask != 0);
}

ZBUS_LISTENER_DEFINE(app_conn_lis, conn_state_cb);
ZBUS_LISTENER_DEFINE(app_run_req_lis, run_req_cb);
ZBUS_LISTENER_DEFINE(app_bthome_lis, bthome_cb);

ZBUS_CHAN_ADD_OBS(conn_state_chan, app_conn_lis, 0);
ZBUS_CHAN_ADD_OBS(run_req_chan, app_run_req_lis, 0);
/* After the BTHome module (priority 0), which has to store the values
 * before the state machine asks for them to be advertised. */
ZBUS_CHAN_ADD_OBS(bthome_chan, app_bthome_lis, 1);

static int app_sm_init(void)
{
	smf_set_initial(SMF_CTX(&sm), &states[S_BOOT]);
	return 0;
}

SYS_INIT(app_sm_init, APPLICATION, CONFIG_PHYFOB_APP_INIT_PRIORITY);
