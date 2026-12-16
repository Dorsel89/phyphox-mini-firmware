/*
 * Definition of the zbus channels declared in events.h.
 *
 * No observers are listed here on purpose: every module attaches its own
 * listener with ZBUS_CHAN_ADD_OBS() in its own source file, so this file
 * does not have to know who listens.
 */

#include "events/events.h"

ZBUS_CHAN_DEFINE(conn_state_chan, struct conn_state_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.connected = false));

ZBUS_CHAN_DEFINE(run_req_chan, struct run_req_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.cmd = RUN_CMD_PAUSE));

ZBUS_CHAN_DEFINE(run_ctrl_chan, struct run_ctrl_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.running = false));

ZBUS_CHAN_DEFINE(app_state_chan, struct app_state_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.state = APP_STATE_BOOT));

ZBUS_CHAN_DEFINE(sensor_cfg_chan, struct sensor_cfg_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.len = 0));

ZBUS_CHAN_DEFINE(sensor_data_chan, struct sensor_data_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.len = 0));

ZBUS_CHAN_DEFINE(datalog_cmd_chan, struct datalog_cmd_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.cmd = DATALOG_CMD_STOP));

ZBUS_CHAN_DEFINE(bthome_chan, struct bthome_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.mask = 0));

ZBUS_CHAN_DEFINE(battery_chan, struct battery_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.percent = 100));

ZBUS_CHAN_DEFINE(time_sync_chan, struct time_sync_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.utc_ms = 0));

ZBUS_CHAN_DEFINE(motion_ctrl_chan, struct motion_ctrl_msg, NULL, NULL,
		 ZBUS_OBSERVERS_EMPTY, ZBUS_MSG_INIT(.start = false));

#if defined(CONFIG_PHYFOB_MOTIONLOG)
/* Filled by the LSM6DSR module, emptied by the datalogger. When it is full
 * the samples wait in the FIFO of the sensor. */
K_MSGQ_DEFINE(motion_q, sizeof(struct motion_block), CONFIG_PHYFOB_MOTIONLOG_BLOCKS, 8);
#endif
