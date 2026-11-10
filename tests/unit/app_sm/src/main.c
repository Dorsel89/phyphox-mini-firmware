/*
 * Unit test of the device state machine (app/src/app/app_sm.c).
 *
 * The state machine is driven only through zbus (conn_state_chan,
 * run_req_chan, bthome_chan) and observed through app_state_chan and
 * run_ctrl_chan. It runs on the system work queue, so after every publish the
 * test sleeps a few milliseconds to let it work.
 *
 * Singleton problem: the state machine keeps its state between test cases
 * and cannot be re-initialised. Instead of one long ordered scenario, every
 * case starts from ADV_IDLE: the "before" hook brings the machine there from
 * wherever the previous case left it (see ensure_idle()). That keeps the
 * cases independent of the order Ztest runs them in. The one thing that can
 * only happen once, the BOOT phase, is run in the suite "setup" function,
 * its results are checked by test_boot_to_adv_idle().
 *
 * Every state or run message seen by the observers is appended to one common
 * log, so the order of messages (e.g. "running = false" before the new
 * advertising state) can be checked.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "app/app_time.h"
#include "events/events.h"

#define SETTLE K_MSEC(10)
/* a little longer than CONFIG_PHYFOB_*_SECONDS = 1 */
#define TIMEOUT_WAIT K_MSEC(1200)

/* --- log of what the observers see ---------------------------------------- */

struct entry {
	char kind; /* 'S' = app_state_chan, 'R' = run_ctrl_chan */
	int val;   /* S: enum app_state; R: running (0/1) */
	int64_t t0;
};

static struct entry evlog[32];
static int evlog_n;

static void evlog_add(char kind, int val, int64_t t0)
{
	if (evlog_n < ARRAY_SIZE(evlog)) {
		evlog[evlog_n++] = (struct entry){kind, val, t0};
	}
}

static void state_cb(const struct zbus_channel *chan)
{
	const struct app_state_msg *msg = zbus_chan_const_msg(chan);

	evlog_add('S', msg->state, 0);
}

static void run_cb(const struct zbus_channel *chan)
{
	const struct run_ctrl_msg *msg = zbus_chan_const_msg(chan);

	evlog_add('R', msg->running, msg->t0_ticks);
}

ZBUS_LISTENER_DEFINE(test_state_lis, state_cb);
ZBUS_LISTENER_DEFINE(test_run_lis, run_cb);
/* after the observers of the firmware (priority 0) */
ZBUS_CHAN_ADD_OBS(app_state_chan, test_state_lis, 5);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, test_run_lis, 5);

/* --- helpers --------------------------------------------------------------- */

static void settle(void)
{
	k_sleep(SETTLE);
}

static enum app_state state(void)
{
	struct app_state_msg msg;

	zassert_ok(zbus_chan_read(&app_state_chan, &msg, K_NO_WAIT));
	return msg.state;
}

static void pub_conn(bool connected, uint16_t interval)
{
	const struct conn_state_msg msg = {
		.connected = connected, .interval = interval, .latency = 0, .timeout = 400,
		.mtu = 247};

	zassert_ok(zbus_chan_pub(&conn_state_chan, &msg, K_MSEC(100)));
	settle();
}

static void pub_run(uint8_t cmd)
{
	const struct run_req_msg msg = {.cmd = cmd};

	zassert_ok(zbus_chan_pub(&run_req_chan, &msg, K_MSEC(100)));
	settle();
}

static void pub_bthome(uint8_t mask)
{
	const struct bthome_msg msg = {.mask = mask, .co2_ppm = 500.0f, .temperature_c = 21.5f,
				       .humidity_rh = 40.0f, .pressure_hpa = 1000.0f};

	zassert_ok(zbus_chan_pub(&bthome_chan, &msg, K_MSEC(100)));
	settle();
}

static void expect(int i, char kind, int val)
{
	zassert_true(i < evlog_n, "log entry %d missing (only %d entries)", i, evlog_n);
	zassert_equal(evlog[i].kind, kind, "entry %d: kind %c", i, evlog[i].kind);
	zassert_equal(evlog[i].val, val, "entry %d (%c): value %d", i, kind, evlog[i].val);
}

/* Bring the machine to ADV_IDLE; costs a timeout (1 s) at most. */
static void ensure_idle(void)
{
	switch (state()) {
	case APP_STATE_ADV_IDLE:
		break;
	case APP_STATE_ADV_BTHOME:
		pub_bthome(0);
		break;
	case APP_STATE_ADV_FAST:
		k_sleep(TIMEOUT_WAIT);
		break;
	case APP_STATE_CONNECTED:
	case APP_STATE_MEASURING:
		pub_conn(false, 0);
		k_sleep(TIMEOUT_WAIT);
		break;
	default:
		zassert_unreachable("unexpected state %d", state());
	}
	zassert_equal(state(), APP_STATE_ADV_IDLE);
}

static void connect(void)
{
	pub_conn(true, 24);
	zassert_equal(state(), APP_STATE_CONNECTED);
}

static void start_measuring(void)
{
	connect();
	pub_run(RUN_CMD_START);
	zassert_equal(state(), APP_STATE_MEASURING);
}

/* --- suite ----------------------------------------------------------------- */

static struct {
	enum app_state before;
	enum app_state after_start;
	int evlog_after_start;
	enum app_state after_down;
	int first_state;
	int first_kind;
} boot;

static void *setup(void)
{
	/* BOOT phase: runs once, before any case. */
	boot.before = state();
	pub_run(RUN_CMD_START); /* must be ignored while the stack is not ready */
	boot.after_start = state();
	boot.evlog_after_start = evlog_n;
	pub_conn(false, 0); /* "Bluetooth is ready" */
	boot.after_down = state();
	boot.first_kind = evlog[0].kind;
	boot.first_state = evlog[0].val;
	return NULL;
}

static void before(void *fixture)
{
	ensure_idle();
	evlog_n = 0;
}

ZTEST(app_sm, test_boot_to_adv_idle)
{
	zassert_equal(boot.before, APP_STATE_BOOT);
	zassert_equal(boot.after_start, APP_STATE_BOOT, "start must not leave BOOT");
	zassert_equal(boot.evlog_after_start, 0);
	zassert_equal(boot.after_down, APP_STATE_ADV_IDLE);
	zassert_equal(boot.first_kind, 'S');
	zassert_equal(boot.first_state, APP_STATE_ADV_IDLE);
}

ZTEST(app_sm, test_idle_to_connected)
{
	pub_conn(true, 24);
	zassert_equal(evlog_n, 1);
	expect(0, 'S', APP_STATE_CONNECTED);
}

ZTEST(app_sm, test_start_enters_measuring)
{
	int64_t before_ticks, after_ticks;

	connect();
	evlog_n = 0;

	before_ticks = k_uptime_ticks();
	pub_run(RUN_CMD_START);
	after_ticks = k_uptime_ticks();

	zassert_equal(evlog_n, 2);
	expect(0, 'S', APP_STATE_MEASURING);
	expect(1, 'R', 1);
	/* t0 was taken in between, and is what app_time hands out */
	zassert_true(evlog[1].t0 >= before_ticks && evlog[1].t0 <= after_ticks,
		     "t0 %lld not in [%lld, %lld]", evlog[1].t0, before_ticks, after_ticks);
	zassert_equal(app_time_get_t0(), evlog[1].t0);
}

ZTEST(app_sm, test_second_start_is_ignored)
{
	int64_t t0;

	start_measuring();
	t0 = app_time_get_t0();
	evlog_n = 0;

	k_sleep(K_MSEC(20)); /* a restart would take a later t0 */
	pub_run(RUN_CMD_START);

	zassert_equal(evlog_n, 0, "a second start must publish nothing");
	zassert_equal(state(), APP_STATE_MEASURING);
	zassert_equal(app_time_get_t0(), t0);
}

ZTEST(app_sm, test_pause_and_sync_are_ignored)
{
	connect();
	evlog_n = 0;
	pub_run(RUN_CMD_PAUSE);
	pub_run(RUN_CMD_SYNC);
	pub_run(RUN_CMD_CLEAR); /* nothing to clear while only connected */
	zassert_equal(evlog_n, 0);
	zassert_equal(state(), APP_STATE_CONNECTED);

	pub_run(RUN_CMD_START);
	evlog_n = 0;
	pub_run(RUN_CMD_PAUSE);
	pub_run(RUN_CMD_SYNC);
	zassert_equal(evlog_n, 0, "pause must not end a measurement (as in v1)");
	zassert_equal(state(), APP_STATE_MEASURING);
}

ZTEST(app_sm, test_clear_ends_measurement)
{
	start_measuring();
	evlog_n = 0;

	pub_run(RUN_CMD_CLEAR);

	/* the exit action of MEASURING runs before the entry of CONNECTED */
	zassert_equal(evlog_n, 2);
	expect(0, 'R', 0);
	expect(1, 'S', APP_STATE_CONNECTED);
	zassert_equal(state(), APP_STATE_CONNECTED);

	/* and a new start works again */
	evlog_n = 0;
	pub_run(RUN_CMD_START);
	expect(0, 'S', APP_STATE_MEASURING);
	expect(1, 'R', 1);
}

ZTEST(app_sm, test_start_ignored_while_advertising)
{
	pub_run(RUN_CMD_START);
	zassert_equal(evlog_n, 0);
	zassert_equal(state(), APP_STATE_ADV_IDLE);

	/* also in fast advertising: connect, drop, then start */
	connect();
	pub_conn(false, 0);
	zassert_equal(state(), APP_STATE_ADV_FAST);
	evlog_n = 0;
	pub_run(RUN_CMD_START);
	zassert_equal(evlog_n, 0);
	zassert_equal(state(), APP_STATE_ADV_FAST);
}

ZTEST(app_sm, test_disconnect_while_measuring)
{
	start_measuring();
	evlog_n = 0;

	pub_conn(false, 0);

	zassert_equal(evlog_n, 2);
	expect(0, 'R', 0);
	expect(1, 'S', APP_STATE_ADV_FAST);
}

ZTEST(app_sm, test_disconnect_while_connected)
{
	connect();
	evlog_n = 0;
	pub_conn(false, 0);
	zassert_equal(evlog_n, 1, "no run message: nothing was measuring");
	expect(0, 'S', APP_STATE_ADV_FAST);
}

ZTEST(app_sm, test_fast_advertising_times_out)
{
	connect();
	pub_conn(false, 0);
	evlog_n = 0;
	zassert_equal(state(), APP_STATE_ADV_FAST);

	k_sleep(TIMEOUT_WAIT);

	zassert_equal(evlog_n, 1);
	expect(0, 'S', APP_STATE_ADV_IDLE);
}

ZTEST(app_sm, test_bthome_burst_and_timeout)
{
	pub_bthome(LOG_SENSOR_ALL);
	zassert_equal(evlog_n, 1);
	expect(0, 'S', APP_STATE_ADV_BTHOME);

	k_sleep(TIMEOUT_WAIT);
	zassert_equal(evlog_n, 2);
	expect(1, 'S', APP_STATE_ADV_IDLE);
}

ZTEST(app_sm, test_bthome_ignored_during_fast_advertising)
{
	connect();
	pub_conn(false, 0);
	evlog_n = 0;

	pub_bthome(LOG_SENSOR_ALL);
	zassert_equal(evlog_n, 0);
	zassert_equal(state(), APP_STATE_ADV_FAST);

	k_sleep(TIMEOUT_WAIT);
	zassert_equal(evlog_n, 1);
	expect(0, 'S', APP_STATE_ADV_IDLE); /* not ADV_BTHOME */
}

ZTEST(app_sm, test_bthome_mask_zero_ends_burst)
{
	pub_bthome(LOG_SENSOR_ALL);
	pub_bthome(0);
	zassert_equal(evlog_n, 2);
	expect(0, 'S', APP_STATE_ADV_BTHOME);
	expect(1, 'S', APP_STATE_ADV_IDLE);

	/* the burst timer is gone: nothing more happens later */
	k_sleep(TIMEOUT_WAIT);
	zassert_equal(evlog_n, 2);

	/* "off" while idle does nothing */
	pub_bthome(0);
	zassert_equal(evlog_n, 2);
}

ZTEST(app_sm, test_connect_during_burst)
{
	pub_bthome(LOG_SENSOR_ALL);
	pub_conn(true, 24);
	zassert_equal(evlog_n, 2);
	expect(0, 'S', APP_STATE_ADV_BTHOME);
	expect(1, 'S', APP_STATE_CONNECTED);

	/* the cancelled burst timer must not fire into the connection */
	k_sleep(TIMEOUT_WAIT);
	zassert_equal(evlog_n, 2);
	zassert_equal(state(), APP_STATE_CONNECTED);
}

ZTEST(app_sm, test_parameter_update_changes_nothing)
{
	connect();
	evlog_n = 0;
	pub_conn(true, 6); /* same link, new connection interval */
	pub_conn(true, 12);
	zassert_equal(evlog_n, 0);
	zassert_equal(state(), APP_STATE_CONNECTED);

	pub_run(RUN_CMD_START);
	evlog_n = 0;
	pub_conn(true, 24);
	zassert_equal(evlog_n, 0, "a parameter update must not stop a measurement");
	zassert_equal(state(), APP_STATE_MEASURING);
}

ZTEST(app_sm, test_failed_connection_restarts_fast_advertising)
{
	/* "not connected" while advertising = a connection attempt failed */
	pub_conn(false, 0);
	zassert_equal(evlog_n, 1);
	expect(0, 'S', APP_STATE_ADV_FAST);

	k_sleep(TIMEOUT_WAIT);
	expect(1, 'S', APP_STATE_ADV_IDLE);

	/* also out of a burst */
	evlog_n = 0;
	pub_bthome(LOG_SENSOR_ALL);
	pub_conn(false, 0);
	zassert_equal(evlog_n, 2);
	expect(0, 'S', APP_STATE_ADV_BTHOME);
	expect(1, 'S', APP_STATE_ADV_FAST);
}

ZTEST_SUITE(app_sm, NULL, setup, before, NULL, NULL);
