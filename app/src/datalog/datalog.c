/*
 * Standalone data logger.
 *
 * While no phone is connected the logger records into a ring buffer in the
 * external flash, in one of two modes; a phone reads it out later.
 *
 * - Environment (envlog.c): every interval one reading of CO2, temperature,
 *   humidity and pressure.
 * - Motion (motionlog.c, motionlog_sm.c): acceleration and/or angular rate
 *   of the LSM6DSR at 12.5-208 Hz. A recording is armed by a command over a
 *   connection, begins when the phone disconnects (after an optional delay)
 *   and ends when a phone connects again, after
 *   CONFIG_PHYFOB_MOTIONLOG_AUTOSTOP_MIN minutes or with a reset.
 *
 * Only one mode at a time: switching erases the ring. The ring itself and
 * the logger clock are in ring.c.
 *
 * This file: start-up, settings, commands and the zbus listeners.
 * Everything that touches the flash runs on the datalog work queue, one job
 * at a time, so no locking is needed around the ring.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "ble/ble.h"
#include "datalog/datalog_internal.h"

LOG_MODULE_REGISTER(datalog, CONFIG_PHYFOB_DATALOG_LOG_LEVEL);

/* Logging interval used when a start command gives none (as in v1). */
#define DEFAULT_INTERVAL_S 30
/* What a device that was never configured logs (as in v1). */
#define FIRST_BOOT_INTERVAL_S 300

#define NOTIFY_TIMEOUT K_SECONDS(5)

struct cfg_blob cfg;
struct motion_cfg_blob mcfg;
static bool cfg_loaded;

/* Copy of the state for readers in other threads (GATT read). */
static struct k_spinlock state_lock;
static struct datalog_state state;

atomic_t datalog_connected;
atomic_t datalog_measuring;
static atomic_t dump_queued;

/* The time a client sent, waiting for sync_work. */
static struct k_spinlock sync_lock;
static struct time_sync_msg sync_pending;

K_THREAD_STACK_DEFINE(datalog_stack, CONFIG_PHYFOB_DATALOG_STACK_SIZE);
struct k_work_q datalog_wq;

K_MSGQ_DEFINE(cmd_q, sizeof(struct datalog_cmd_msg), 4, 1);
/* link up (1) / down (0), in order, so a short connection is not missed */
K_MSGQ_DEFINE(link_q, sizeof(uint8_t), 8, 1);

static void init_work_handler(struct k_work *work);
static void cmd_work_handler(struct k_work *work);
static void sync_work_handler(struct k_work *work);
static void link_work_handler(struct k_work *work);

static K_WORK_DEFINE(init_work, init_work_handler);
static K_WORK_DEFINE(cmd_work, cmd_work_handler);
static K_WORK_DEFINE(sync_work, sync_work_handler);
static K_WORK_DEFINE(link_work, link_work_handler);

/* --- state ----------------------------------------------------------------- */

void state_update(void)
{
	struct datalog_state st = {
		.running = cfg.running != 0,
		.mask = cfg.mask,
		.interval_s = cfg.interval_s,
		.bthome = cfg.bthome != 0,
	};
	k_spinlock_key_t key;

	if (ring.fa != NULL) {
		motionlog_get_state(&st);
	}
	key = k_spin_lock(&state_lock);
	state = st;
	k_spin_unlock(&state_lock, key);
}

void datalog_get_state(struct datalog_state *out)
{
	k_spinlock_key_t key = k_spin_lock(&state_lock);

	*out = state;
	k_spin_unlock(&state_lock, key);
}

void datalog_state_encode(uint8_t *out, const struct datalog_state *st)
{
	/* bytes 0-4 as in v1: "running" is the command that recreates it */
	out[0] = st->running ? DATALOG_CMD_START : DATALOG_CMD_STOP;
	out[1] = st->mask;
	sys_put_le16(st->interval_s, &out[2]);
	out[4] = st->bthome ? 1 : 0;
	/* bytes 5-32 as in firmware 1.2.0 */
	out[5] = st->mode;
	out[6] = st->motion_state;
	out[7] = st->end_reason;
	out[8] = st->sensors;
	out[9] = st->odr;
	out[10] = st->range_acc;
	out[11] = st->range_gyr;
	sys_put_le16(st->delay_s, &out[12]);
	sys_put_le32(st->samples, &out[14]);
	sys_put_le16(st->recordings, &out[18]);
	sys_put_le32(st->utc_start, &out[20]);
	sys_put_le32(st->duration_ms, &out[24]);
	out[28] = st->flags;
	sys_put_le32(st->period_ns, &out[29]);
	/* new in 2.0.0 */
	sys_put_le32(st->capacity, &out[33]);
}

/* --- settings -------------------------------------------------------------- */

#define SETTING_CFG    "datalog/cfg"
#define SETTING_MOTION "datalog/motion"

void cfg_save(void)
{
	/* NVS does not write a value that is already stored. */
	int err = settings_save_one(SETTING_CFG, &cfg, sizeof(cfg));

	/* A board that never used the motion logger needs no record. */
	if (err == 0 && (mcfg.mode != DATALOG_MODE_ENV || mcfg.sensors != 0)) {
		err = settings_save_one(SETTING_MOTION, &mcfg, sizeof(mcfg));
	}
	if (err != 0) {
		LOG_ERR("saving the settings failed (%d)", err);
	}
	state_update();
}

static int cfg_setting_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (strcmp(key, "cfg") == 0 && len == sizeof(cfg)) {
		if (read_cb(cb_arg, &cfg, sizeof(cfg)) != sizeof(cfg)) {
			return -EIO;
		}
		cfg.mask &= LOG_SENSOR_ALL;
		cfg_loaded = true;
		return 0;
	}
	if (strcmp(key, "motion") == 0 && len == sizeof(mcfg)) {
		struct motion_cfg_blob m;

		if (read_cb(cb_arg, &m, sizeof(m)) != sizeof(m)) {
			return -EIO;
		}
		/* only settings a start command would have accepted */
		if (m.mode > DATALOG_MODE_MOTION || (m.sensors & ~MOTION_SENSOR_ALL) ||
		    m.odr > MOTION_ODR_MAX || !motion_acc_range_ok(m.range_acc) ||
		    !motion_gyr_range_ok(m.range_gyr)) {
			return -EINVAL;
		}
		mcfg = m;
		return 0;
	}
	return -ENOENT;
}

SETTINGS_STATIC_HANDLER_DEFINE(datalog, "datalog", NULL, cfg_setting_set, NULL, NULL);

/*
 * Firmware v1 kept its logger settings in the external flash at 0xFF000:
 * 16 byte records appended one after the other, the last valid one counts.
 * That address now lies inside the datalog partition and keeps its content
 * until the ring gets there, so the settings of a device that is flashed
 * from v1 to v2 can be taken over once. (Firmware 1.2.0 adds records with
 * the magic "MIMU" for the motion logger; they are skipped.)
 */
#define V1_CFG_ADDRESS 0xFF000
#define V1_CFG_MAGIC   0x4746434dUL /* "MCFG" */
#define V1_CFG_VERSION 1
#define V1_CFG_SIZE    16

static bool cfg_import_v1(void)
{
	off_t base = V1_CFG_ADDRESS - ring.fa->fa_off;
	bool found = false;

	if (base < 0 || base + DATALOG_SECTOR_SIZE > ring.fa->fa_size) {
		return false;
	}

	for (uint32_t i = 0; i < DATALOG_SECTOR_SIZE / V1_CFG_SIZE; i++) {
		uint8_t rec[V1_CFG_SIZE];

		if (flash_area_read(ring.fa, base + i * sizeof(rec), rec, sizeof(rec)) != 0) {
			break;
		}
		/* magic, version, mask, interval (u16), running, bthome,
		 * 2 reserved bytes, CRC-32 over the first 12 bytes */
		if (sys_get_le32(&rec[0]) != V1_CFG_MAGIC || rec[4] != V1_CFG_VERSION ||
		    sys_get_le32(&rec[12]) != crc32_ieee(rec, 12)) {
			continue;
		}
		cfg.mask = rec[5] & LOG_SENSOR_ALL;
		cfg.interval_s = sys_get_le16(&rec[6]);
		cfg.running = rec[8] != 0;
		cfg.bthome = rec[9] != 0;
		found = true;
	}
	return found;
}

/* --- readout: packets ------------------------------------------------------- */

struct dump_out dump_out;

bool dump_out_open(uint16_t item_max)
{
	dump_out.fill = 0;
	dump_out.sent = 0;
	dump_out.failed = false;
	dump_out.packet_max = MIN(PACKET_MAX, ble_gatt_max_payload());
	return dump_out.packet_max >= item_max;
}

bool dump_out_flush(void)
{
	if (dump_out.fill > 0 && !dump_out.failed) {
		int err = ble_gatt_notify(STREAM_DATALOG, dump_out.packet, dump_out.fill,
					  NOTIFY_TIMEOUT);

		if (err != 0) {
			LOG_WRN("readout aborted (%d)", err);
			dump_out.failed = true;
		}
	}
	dump_out.fill = 0;
	return !dump_out.failed;
}

uint8_t *dump_out_reserve(uint16_t item_max)
{
	/* An item is never split across two notifications. */
	if (dump_out.fill + item_max > dump_out.packet_max && !dump_out_flush()) {
		return NULL;
	}
	return &dump_out.packet[dump_out.fill];
}

void dump_out_commit(uint16_t len)
{
	dump_out.fill += len;
	dump_out.sent++;
}

bool dump_out_go_on(void)
{
	return !dump_out.failed && atomic_get(&datalog_connected) &&
	       atomic_get(&datalog_measuring);
}

/* --- wall-clock time ----------------------------------------------------- */

static void sync_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&sync_lock);
	struct time_sync_msg msg = sync_pending;

	k_spin_unlock(&sync_lock, key);
	ARG_UNUSED(work);

	/* Only the first time of a session is used. The uptime runs through,
	 * so it dates everything the session logs, before and after. */
	if (utc.valid || ring.fa == NULL) {
		return;
	}
	utc.offset = (uint32_t)(msg.utc_ms / 1000) - logger_time_at(msg.uptime_ticks);
	utc.valid = true;
	LOG_INF("wall-clock time known: logger clock + %u s", utc.offset);

	envlog_time_known();
	motionlog_time_known();
}

/* --- commands ------------------------------------------------------------ */

int datalog_validate_cmd(const struct datalog_cmd_msg *cmd)
{
	switch (cmd->cmd) {
	case DATALOG_CMD_START:
		return (cmd->mask & ~LOG_SENSOR_ALL) ? -EINVAL : 0;
	case DATALOG_CMD_STOP:
	case DATALOG_CMD_DUMP:
	case DATALOG_CMD_ERASE:
	case DATALOG_CMD_BTHOME:
		return 0;
	case DATALOG_CMD_MOTION_START:
		if (!IS_ENABLED(CONFIG_PHYFOB_MOTIONLOG) || cmd->mask == 0 ||
		    (cmd->mask & ~MOTION_SENSOR_ALL) || cmd->odr < MOTION_ODR_MIN ||
		    cmd->odr > MOTION_ODR_MAX || !motion_acc_range_ok(cmd->range_acc) ||
		    !motion_gyr_range_ok(cmd->range_gyr)) {
			return -EINVAL;
		}
		return 0;
	case DATALOG_CMD_MOTION_DUMP:
		return IS_ENABLED(CONFIG_PHYFOB_MOTIONLOG) ? 0 : -EINVAL;
	case DATALOG_CMD_TEST_FILL:
		return IS_ENABLED(CONFIG_PHYFOB_DATALOG_TEST_FILL) ? 0 : -EINVAL;
	default:
		return -EINVAL;
	}
}

/* The motion data is not continued by the environment logger. */
static void leave_motion_mode(void)
{
	if (mcfg.mode == DATALOG_MODE_MOTION) {
		motionlog_stop();
		mcfg.mode = DATALOG_MODE_ENV;
		(void)ring_clear();
		motionlog_summary_update();
	}
}

static void cmd_work_handler(struct k_work *work)
{
	struct datalog_cmd_msg cmd;

	ARG_UNUSED(work);

	while (k_msgq_get(&cmd_q, &cmd, K_NO_WAIT) == 0) {
		if (ring.fa == NULL) {
			atomic_set(&dump_queued, 0);
			continue;
		}

		switch (cmd.cmd) {
		case DATALOG_CMD_START:
			leave_motion_mode();
			/* Unlike v1 a new sensor selection does not erase the
			 * log: every segment says which values it holds. */
			cfg.mask = cmd.mask;
			cfg.interval_s = cmd.param ? cmd.param : DEFAULT_INTERVAL_S;
			cfg.running = 1;
			cfg_save();
			envlog_tick_start();
			break;
		case DATALOG_CMD_STOP:
			/* whichever mode: environment logging stops, an armed
			 * motion recording is disarmed */
			cfg.running = 0;
			motionlog_stop();
			cfg_save();
			envlog_tick_start();
			break;
		case DATALOG_CMD_DUMP:
			/* Only environment data: an old readout experiment must
			 * never take motion data for environment values. */
			if (mcfg.mode == DATALOG_MODE_ENV) {
				envlog_dump(cmd.param);
			}
			atomic_set(&dump_queued, 0);
			break;
		case DATALOG_CMD_ERASE:
			(void)ring_clear();
			motionlog_summary_update();
			break;
		case DATALOG_CMD_BTHOME:
			cfg.bthome = cmd.param != 0;
			cfg_save();
			if (!cfg.bthome) {
				/* ends a burst that may be running */
				struct bthome_msg off = {.mask = 0};

				(void)zbus_chan_pub(&bthome_chan, &off, PHYFOB_PUB_TIMEOUT);
			}
			break;
#if defined(CONFIG_PHYFOB_MOTIONLOG)
		case DATALOG_CMD_MOTION_START:
			motionlog_arm(&cmd);
			break;
		case DATALOG_CMD_MOTION_DUMP:
			if (mcfg.mode == DATALOG_MODE_MOTION) {
				motionlog_dump(cmd.param);
			}
			atomic_set(&dump_queued, 0);
			break;
#endif
#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
		case DATALOG_CMD_TEST_FILL:
			if (mcfg.mode == DATALOG_MODE_ENV) {
				envlog_test_fill(cmd.param);
			}
			break;
#endif
		default:
			break;
		}
		state_update();
	}
}

static void link_work_handler(struct k_work *work)
{
	uint8_t up;

	ARG_UNUSED(work);
	while (k_msgq_get(&link_q, &up, K_NO_WAIT) == 0) {
		if (ring.fa != NULL) {
			motionlog_link(up != 0);
		}
	}
}

/* --- zbus listeners ------------------------------------------------------ */

static void datalog_cmd_cb(const struct zbus_channel *chan)
{
	const struct datalog_cmd_msg *msg = zbus_chan_const_msg(chan);
	bool dump = msg->cmd == DATALOG_CMD_DUMP || msg->cmd == DATALOG_CMD_MOTION_DUMP;

	/* A second readout request while one is queued or running would
	 * only send everything twice. */
	if (dump && !atomic_cas(&dump_queued, 0, 1)) {
		return;
	}
	if (k_msgq_put(&cmd_q, msg, K_NO_WAIT) != 0) {
		if (dump) {
			atomic_set(&dump_queued, 0);
		}
		return;
	}
	k_work_submit_to_queue(&datalog_wq, &cmd_work);
}

static void conn_state_cb(const struct zbus_channel *chan)
{
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);
	/* The channel is also published when only the connection parameters
	 * change; the motion logger cares about up and down only. */
	bool was = atomic_set(&datalog_connected, msg->connected) != 0;
	uint8_t up = msg->connected;

	if (was != msg->connected) {
		if (k_msgq_put(&link_q, &up, K_NO_WAIT) != 0) {
			LOG_ERR("link event lost");
			return;
		}
		k_work_submit_to_queue(&datalog_wq, &link_work);
	}
}

static void run_ctrl_cb(const struct zbus_channel *chan)
{
	const struct run_ctrl_msg *msg = zbus_chan_const_msg(chan);

	atomic_set(&datalog_measuring, msg->running);
}

static void time_sync_cb(const struct zbus_channel *chan)
{
	const struct time_sync_msg *msg = zbus_chan_const_msg(chan);
	k_spinlock_key_t key = k_spin_lock(&sync_lock);

	sync_pending = *msg;
	k_spin_unlock(&sync_lock, key);
	k_work_submit_to_queue(&datalog_wq, &sync_work);
}

ZBUS_LISTENER_DEFINE(datalog_cmd_lis, datalog_cmd_cb);
ZBUS_LISTENER_DEFINE(datalog_conn_lis, conn_state_cb);
ZBUS_LISTENER_DEFINE(datalog_run_lis, run_ctrl_cb);
ZBUS_LISTENER_DEFINE(datalog_sync_lis, time_sync_cb);

ZBUS_CHAN_ADD_OBS(datalog_cmd_chan, datalog_cmd_lis, 0);
ZBUS_CHAN_ADD_OBS(conn_state_chan, datalog_conn_lis, 0);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, datalog_run_lis, 0);
ZBUS_CHAN_ADD_OBS(time_sync_chan, datalog_sync_lis, 0);

/* --- start-up ------------------------------------------------------------ */

static void init_work_handler(struct k_work *work)
{
	const struct flash_area *fa;
	int err = flash_area_open(PARTITION_ID(datalog_partition), &fa);

	ARG_UNUSED(work);

	if (err != 0 || !flash_area_device_is_ready(fa)) {
		LOG_ERR("flash not available (%d), logging disabled", err);
		state_update();
		return;
	}

	ring.sectors = fa->fa_size / DATALOG_SECTOR_SIZE;
	ring.fa = fa;
	ring_scan();

	if (!cfg_loaded) {
		if (!cfg_import_v1()) {
			cfg = (struct cfg_blob){
				.mask = LOG_SENSOR_ALL,
				.running = 1,
				.interval_s = FIRST_BOOT_INTERVAL_S,
			};
		}
		cfg_save();
	}
	/* only one mode runs */
	if (mcfg.mode == DATALOG_MODE_MOTION) {
		cfg.running = 0;
	}
	motionlog_init();
	state_update();
	envlog_tick_start();
}

static int datalog_init(void)
{
	const struct k_work_queue_config wq_cfg = {.name = "datalog"};

	k_work_queue_start(&datalog_wq, datalog_stack, K_THREAD_STACK_SIZEOF(datalog_stack),
			   CONFIG_PHYFOB_DATALOG_PRIORITY, &wq_cfg);
	/* Scanning the flash takes a moment; do not hold up the boot. */
	k_work_submit_to_queue(&datalog_wq, &init_work);
	return 0;
}

SYS_INIT(datalog_init, APPLICATION, CONFIG_PHYFOB_DATALOG_INIT_PRIORITY);
