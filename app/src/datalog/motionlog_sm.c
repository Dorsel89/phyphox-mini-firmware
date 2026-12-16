/*
 * When a motion recording starts and ends, see motionlog_sm.h.
 */

#include <zephyr/smf.h>

#include "datalog/datalog.h"
#include "datalog/motionlog_sm.h"

enum {
	S_IDLE,
	S_ARMED,
	S_WAITING,
	S_RECORDING,
};

static const struct smf_state states[];

static struct {
	struct smf_ctx ctx; /* must be the first member */
	enum motion_evt evt;
	/* a link is up: an arm command can only arrive over one, but a link
	 * event may be on its way */
	bool connected;
	/* why the recording ends, for the exit action of RECORDING */
	uint8_t end_reason;
} sm;

static void go(int state)
{
	smf_set_state(SMF_CTX(&sm), &states[state]);
}

/* --- IDLE ------------------------------------------------------------------ */

static enum smf_state_result idle_run(void *obj)
{
	if (sm.evt == MOTION_EVT_ARM) {
		go(sm.connected ? S_ARMED : S_WAITING);
	}
	return SMF_EVENT_HANDLED;
}

/* --- ARMED: begins with the next disconnect --------------------------------- */

static enum smf_state_result armed_run(void *obj)
{
	switch (sm.evt) {
	case MOTION_EVT_STOP:
		go(S_IDLE);
		break;
	case MOTION_EVT_LINK_DOWN:
		go(S_WAITING);
		break;
	default:
		/* a second arm only changes the settings */
		break;
	}
	return SMF_EVENT_HANDLED;
}

/* --- WAITING: start delay ----------------------------------------------------- */

static void waiting_entry(void *obj)
{
	motionlog_act_delay_start();
}

static enum smf_state_result waiting_run(void *obj)
{
	switch (sm.evt) {
	case MOTION_EVT_DELAY_DONE:
		go(S_RECORDING);
		break;
	case MOTION_EVT_LINK_UP:
		/* nothing recorded yet: it stays armed */
		go(S_ARMED);
		break;
	case MOTION_EVT_STOP:
		go(S_IDLE);
		break;
	default:
		break;
	}
	return SMF_EVENT_HANDLED;
}

static void waiting_exit(void *obj)
{
	motionlog_act_delay_cancel();
}

/* --- RECORDING ------------------------------------------------------------- */

static void recording_entry(void *obj)
{
	sm.end_reason = DATALOG_END_STOP;
	motionlog_act_record_start();
}

static enum smf_state_result recording_run(void *obj)
{
	switch (sm.evt) {
	case MOTION_EVT_LINK_UP:
		sm.end_reason = DATALOG_END_CONNECT;
		break;
	case MOTION_EVT_AUTOSTOP:
		sm.end_reason = DATALOG_END_AUTOSTOP;
		break;
	case MOTION_EVT_STOP:
	case MOTION_EVT_SENSOR_ENDED:
		sm.end_reason = DATALOG_END_STOP;
		break;
	default:
		return SMF_EVENT_HANDLED;
	}
	/* a recording is never continued: the next one needs a new arm */
	go(S_IDLE);
	return SMF_EVENT_HANDLED;
}

static void recording_exit(void *obj)
{
	motionlog_act_record_stop(sm.end_reason);
}

static const struct smf_state states[] = {
	[S_IDLE] = SMF_CREATE_STATE(NULL, idle_run, NULL, NULL, NULL),
	[S_ARMED] = SMF_CREATE_STATE(NULL, armed_run, NULL, NULL, NULL),
	[S_WAITING] = SMF_CREATE_STATE(waiting_entry, waiting_run, waiting_exit, NULL, NULL),
	[S_RECORDING] = SMF_CREATE_STATE(recording_entry, recording_run, recording_exit, NULL,
					 NULL),
};

void motionlog_sm_init(void)
{
	sm.connected = false;
	smf_set_initial(SMF_CTX(&sm), &states[S_IDLE]);
}

void motionlog_sm_event(enum motion_evt evt)
{
	if (evt == MOTION_EVT_LINK_UP) {
		sm.connected = true;
	} else if (evt == MOTION_EVT_LINK_DOWN) {
		sm.connected = false;
	}
	sm.evt = evt;
	(void)smf_run_state(SMF_CTX(&sm));
}

uint8_t motionlog_sm_state(void)
{
	const struct smf_state *cur = SMF_CTX(&sm)->current;

	if (cur == &states[S_ARMED]) {
		return DATALOG_MOTION_ARMED;
	}
	if (cur == &states[S_WAITING]) {
		return DATALOG_MOTION_WAITING;
	}
	if (cur == &states[S_RECORDING]) {
		return DATALOG_MOTION_RECORDING;
	}
	return DATALOG_MOTION_IDLE;
}
