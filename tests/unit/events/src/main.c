/*
 * Unit test of the event bus (app/src/events/events.c): a message published
 * on a channel reaches every registered observer. Acceptance test of plan
 * step B1.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "events/events.h"

/* --- two listeners on run_ctrl_chan --------------------------------------- */

static struct {
	int calls;
	struct run_ctrl_msg msg;
} run_seen[2];

static void run_cb_a(const struct zbus_channel *chan)
{
	run_seen[0].msg = *(const struct run_ctrl_msg *)zbus_chan_const_msg(chan);
	run_seen[0].calls++;
}

static void run_cb_b(const struct zbus_channel *chan)
{
	run_seen[1].msg = *(const struct run_ctrl_msg *)zbus_chan_const_msg(chan);
	run_seen[1].calls++;
}

ZBUS_LISTENER_DEFINE(run_lis_a, run_cb_a);
ZBUS_LISTENER_DEFINE(run_lis_b, run_cb_b);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, run_lis_a, 1);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, run_lis_b, 2);

/* --- two listeners on sensor_data_chan (pointer payload) ------------------- */

static const uint8_t payload[] = {1, 2, 3, 4, 5};

static struct {
	int calls;
	enum data_stream stream;
	const uint8_t *buf;
	uint16_t len;
	uint8_t first_byte; /* read during the publish: the buffer is only
			     * guaranteed to be valid until pub returns */
} data_seen[2];

static void data_cb_common(int i, const struct zbus_channel *chan)
{
	const struct sensor_data_msg *msg = zbus_chan_const_msg(chan);

	data_seen[i].stream = msg->stream;
	data_seen[i].buf = msg->buf;
	data_seen[i].len = msg->len;
	data_seen[i].first_byte = msg->buf[0];
	data_seen[i].calls++;
}

static void data_cb_a(const struct zbus_channel *chan)
{
	data_cb_common(0, chan);
}

static void data_cb_b(const struct zbus_channel *chan)
{
	data_cb_common(1, chan);
}

ZBUS_LISTENER_DEFINE(data_lis_a, data_cb_a);
ZBUS_LISTENER_DEFINE(data_lis_b, data_cb_b);
ZBUS_CHAN_ADD_OBS(sensor_data_chan, data_lis_a, 1);
ZBUS_CHAN_ADD_OBS(sensor_data_chan, data_lis_b, 2);

static void before(void *fixture)
{
	memset(run_seen, 0, sizeof(run_seen));
	memset(data_seen, 0, sizeof(data_seen));
}

ZTEST(events, test_run_ctrl_reaches_all_observers)
{
	const struct run_ctrl_msg msg = {.running = true, .t0_ticks = 0x123456789ALL};

	zassert_ok(zbus_chan_pub(&run_ctrl_chan, &msg, K_NO_WAIT));

	for (int i = 0; i < 2; i++) {
		zassert_equal(run_seen[i].calls, 1, "observer %d", i);
		zassert_true(run_seen[i].msg.running);
		zassert_equal(run_seen[i].msg.t0_ticks, 0x123456789ALL);
	}

	const struct run_ctrl_msg stop = {.running = false, .t0_ticks = -7};

	zassert_ok(zbus_chan_pub(&run_ctrl_chan, &stop, K_NO_WAIT));
	for (int i = 0; i < 2; i++) {
		zassert_equal(run_seen[i].calls, 2, "observer %d", i);
		zassert_false(run_seen[i].msg.running);
		zassert_equal(run_seen[i].msg.t0_ticks, -7);
	}
}

ZTEST(events, test_sensor_data_passes_the_pointer)
{
	const struct sensor_data_msg msg = {
		.stream = STREAM_LSM6DSR_GYR, .buf = payload, .len = sizeof(payload)};
	struct sensor_data_msg stored;

	zassert_ok(zbus_chan_pub(&sensor_data_chan, &msg, K_NO_WAIT));

	for (int i = 0; i < 2; i++) {
		zassert_equal(data_seen[i].calls, 1, "observer %d", i);
		zassert_equal(data_seen[i].stream, STREAM_LSM6DSR_GYR);
		/* the very same buffer, not a copy */
		zassert_equal_ptr(data_seen[i].buf, payload);
		zassert_equal(data_seen[i].len, sizeof(payload));
		zassert_equal(data_seen[i].first_byte, 1);
	}

	zassert_ok(zbus_chan_read(&sensor_data_chan, &stored, K_NO_WAIT));
	zassert_equal_ptr(stored.buf, payload);
	zassert_equal(stored.len, sizeof(payload));
}

ZTEST(events, test_default_messages)
{
	/* Only meaningful before anything was published on these channels. */
	struct conn_state_msg conn;
	struct battery_msg bat;
	struct bthome_msg bth;

	zassert_ok(zbus_chan_read(&conn_state_chan, &conn, K_NO_WAIT));
	zassert_false(conn.connected);
	zassert_ok(zbus_chan_read(&battery_chan, &bat, K_NO_WAIT));
	zassert_equal(bat.percent, 100);
	zassert_ok(zbus_chan_read(&bthome_chan, &bth, K_NO_WAIT));
	zassert_equal(bth.mask, 0);
}

ZTEST_SUITE(events, NULL, NULL, before, NULL, NULL);
