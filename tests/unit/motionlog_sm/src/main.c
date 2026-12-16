/*
 * Unit test of the state machine of the motion logger
 * (app/src/datalog/motionlog_sm.c).
 *
 * The state machine only decides; its actions are fakes here that write
 * into a log, so the test sees which action ran in which order. Events are
 * fed directly, as the datalog work queue does; nothing runs in the
 * background.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "datalog/datalog.h"
#include "datalog/motionlog_sm.h"

/* --- fake actions --------------------------------------------------------- */

/* D = delay start, C = delay cancel, R = record start, S<reason> = stop */
static char actions[32];
static uint8_t stop_reason;

static void act(char c)
{
	size_t n = strlen(actions);

	if (n + 1 < sizeof(actions)) {
		actions[n] = c;
		actions[n + 1] = '\0';
	}
}

void motionlog_act_delay_start(void)
{
	act('D');
}

void motionlog_act_delay_cancel(void)
{
	act('C');
}

void motionlog_act_record_start(void)
{
	act('R');
}

void motionlog_act_record_stop(uint8_t reason)
{
	act('S');
	stop_reason = reason;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	motionlog_sm_init();
	actions[0] = '\0';
	stop_reason = 0xFF;
}

static void ev(enum motion_evt e)
{
	motionlog_sm_event(e);
}

#define assert_state(s)   zassert_equal(motionlog_sm_state(), (s), "state %u", motionlog_sm_state())
#define assert_actions(a) zassert_str_equal(actions, (a), "actions \"%s\"", actions)

/* the usual way: arm over a connection, disconnect, delay, record, connect */
static void to_recording(void)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	ev(MOTION_EVT_LINK_DOWN);
	ev(MOTION_EVT_DELAY_DONE);
	assert_state(DATALOG_MOTION_RECORDING);
	actions[0] = '\0';
}

ZTEST(motionlog_sm, test_starts_idle)
{
	assert_state(DATALOG_MOTION_IDLE);
	/* nothing but an arm leaves IDLE */
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_LINK_DOWN);
	ev(MOTION_EVT_DELAY_DONE);
	ev(MOTION_EVT_AUTOSTOP);
	ev(MOTION_EVT_SENSOR_ENDED);
	ev(MOTION_EVT_STOP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("");
}

ZTEST(motionlog_sm, test_full_cycle)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	assert_state(DATALOG_MOTION_ARMED);
	assert_actions("");

	ev(MOTION_EVT_LINK_DOWN);
	assert_state(DATALOG_MOTION_WAITING);
	assert_actions("D");

	ev(MOTION_EVT_DELAY_DONE);
	assert_state(DATALOG_MOTION_RECORDING);
	assert_actions("DCR");

	ev(MOTION_EVT_LINK_UP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("DCRS");
	zassert_equal(stop_reason, DATALOG_END_CONNECT);
}

ZTEST(motionlog_sm, test_arm_while_disconnected)
{
	/* cannot happen over BLE, but a link event may still be queued */
	ev(MOTION_EVT_ARM);
	assert_state(DATALOG_MOTION_WAITING);
	assert_actions("D");
}

ZTEST(motionlog_sm, test_second_arm_keeps_armed)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	ev(MOTION_EVT_ARM);
	assert_state(DATALOG_MOTION_ARMED);
	assert_actions("");
}

ZTEST(motionlog_sm, test_stop_when_armed)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	ev(MOTION_EVT_STOP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("");
}

ZTEST(motionlog_sm, test_reconnect_during_delay)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	ev(MOTION_EVT_LINK_DOWN);
	/* back before anything was recorded: still armed, delay cancelled */
	ev(MOTION_EVT_LINK_UP);
	assert_state(DATALOG_MOTION_ARMED);
	assert_actions("DC");

	/* the next disconnect starts the delay again */
	ev(MOTION_EVT_LINK_DOWN);
	assert_state(DATALOG_MOTION_WAITING);
	assert_actions("DCD");
}

ZTEST(motionlog_sm, test_stop_during_delay)
{
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_ARM);
	ev(MOTION_EVT_LINK_DOWN);
	ev(MOTION_EVT_STOP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("DC");
}

ZTEST(motionlog_sm, test_autostop)
{
	to_recording();
	ev(MOTION_EVT_AUTOSTOP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("S");
	zassert_equal(stop_reason, DATALOG_END_AUTOSTOP);

	/* not continued: the next connect and disconnect record nothing */
	ev(MOTION_EVT_LINK_UP);
	ev(MOTION_EVT_LINK_DOWN);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("S");
}

ZTEST(motionlog_sm, test_stop_command_while_recording)
{
	to_recording();
	ev(MOTION_EVT_STOP);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("S");
	zassert_equal(stop_reason, DATALOG_END_STOP);
}

ZTEST(motionlog_sm, test_sensor_ended)
{
	to_recording();
	ev(MOTION_EVT_SENSOR_ENDED);
	assert_state(DATALOG_MOTION_IDLE);
	assert_actions("S");
	zassert_equal(stop_reason, DATALOG_END_STOP);
}

ZTEST(motionlog_sm, test_recording_ignores_others)
{
	to_recording();
	ev(MOTION_EVT_LINK_DOWN);
	ev(MOTION_EVT_DELAY_DONE);
	ev(MOTION_EVT_ARM);
	assert_state(DATALOG_MOTION_RECORDING);
	assert_actions("");
}

ZTEST(motionlog_sm, test_init_forgets_link)
{
	/* after a reset no link is known: an arm waits (as above) */
	ev(MOTION_EVT_LINK_UP);
	motionlog_sm_init();
	ev(MOTION_EVT_ARM);
	assert_state(DATALOG_MOTION_WAITING);
}

ZTEST_SUITE(motionlog_sm, NULL, NULL, before, NULL, NULL);
