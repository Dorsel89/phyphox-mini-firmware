/**
 * @file
 * @brief When a motion recording starts and ends (Zephyr State Machine Framework).
 *
 * @code
 *          arm (connected)           link down             delay over
 *   IDLE ────────────────► ARMED ─────────────► WAITING ─────────────► RECORDING
 *    ▲  ▲                   │  ▲                  │ link up                 │
 *    │  └───── stop ────────┘  └──────────────────┘                         │
 *    │                         (stays armed, nothing recorded yet)          │
 *    └──── link up / auto-stop / stop / sensor ended ───────────────────────┘
 * @endcode
 *
 * The state machine only decides. What happens is done by the actions
 * below, which motionlog.c provides (a unit test provides fakes). It runs on
 * the datalog work queue, one event at a time.
 *
 * A recording only begins after a start command over a connection, never by
 * itself and never again after a reset.
 */

#ifndef PHYFOB_MOTIONLOG_SM_H_
#define PHYFOB_MOTIONLOG_SM_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum motion_evt {
	/** Start command (0x05) accepted. */
	MOTION_EVT_ARM,
	/** Stop command (0x00), or the environment logger takes over. */
	MOTION_EVT_STOP,
	MOTION_EVT_LINK_UP,
	MOTION_EVT_LINK_DOWN,
	/** The start delay is over. */
	MOTION_EVT_DELAY_DONE,
	MOTION_EVT_AUTOSTOP,
	/** The sensor ended the recording by itself (e.g. a live configuration). */
	MOTION_EVT_SENSOR_ENDED,
};

/* --- actions, implemented by motionlog.c ----------------------------------- */

/** Start the delay timer (MOTION_EVT_DELAY_DONE when it runs out). */
void motionlog_act_delay_start(void);
void motionlog_act_delay_cancel(void);
/** Hand the sensor to the logger and start the auto-stop timer. */
void motionlog_act_record_start(void);
/** Take the sensor back and cancel the auto-stop timer. reason: DATALOG_END_*. */
void motionlog_act_record_stop(uint8_t reason);

/* --- the state machine ----------------------------------------------------- */

/** Start in IDLE (after boot). */
void motionlog_sm_init(void);

/** Feed one event. */
void motionlog_sm_event(enum motion_evt evt);

/** DATALOG_MOTION_* of the current state. */
uint8_t motionlog_sm_state(void);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_MOTIONLOG_SM_H_ */
