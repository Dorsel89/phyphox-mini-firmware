/*
 * Standalone data logger.
 *
 * While no phone is connected the logger wakes up at a fixed interval, takes
 * one reading of the selected sensors and appends it to a ring buffer in the
 * external flash. A phone can later read the log out ("dump").
 *
 * Ring buffer (byte formats: datalog_record.h)
 *   The partition is used sector by sector. Before a sector is written it is
 *   erased and gets a header with a sequence number one higher than that of
 *   the sector before. After a reset the sector with the highest sequence
 *   number is the one in use, and the first empty slot in it is where
 *   writing continues - nothing has to be remembered anywhere else, and the
 *   log survives resets and firmware updates. When the ring is full, the
 *   oldest sector is the next one to be erased.
 *
 * Time
 *   The device has no real-time clock. Records carry the seconds of a
 *   "logger clock" that runs with the uptime and, after a reset, carries on
 *   one second after the last stored record. So the time axis is exact
 *   within one power cycle; a pause without power shows up as no gap at all.
 *
 * Everything in this file that touches the flash runs on the datalog work
 * queue, one job at a time, so no locking is needed around the ring.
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

#include "app/app_time.h"
#include "ble/ble.h"
#include "datalog/datalog.h"
#include "datalog/datalog_record.h"
#include "events/events.h"
#include "sensors/sensor_common.h"

LOG_MODULE_REGISTER(datalog, CONFIG_PHYFOB_DATALOG_LOG_LEVEL);

#define SETTING_KEY "datalog/cfg"

/* Logging interval used when a start command gives none (as in v1). */
#define DEFAULT_INTERVAL_S 30
/* What a device that was never configured logs (as in v1). */
#define FIRST_BOOT_INTERVAL_S 300

#define NOTIFY_TIMEOUT K_SECONDS(5)
#define PACKET_MAX     244
/* Records are read from flash in chunks of this many slots. */
#define CHUNK_SLOTS    16

/* Settings as stored with the settings subsystem. */
struct cfg_blob {
	uint8_t mask;
	uint8_t running;
	uint8_t bthome;
	uint8_t reserved;
	uint16_t interval_s;
} __packed;

static struct {
	const struct flash_area *fa;
	uint32_t sectors;
	/* sector being written, -1 while the log is empty */
	int32_t cur_sector;
	/* next free slot in cur_sector (slot 0 is the header) */
	uint16_t next_slot;
	/* sequence number of cur_sector */
	uint32_t seq;
	/* logger clock at boot [s] */
	uint32_t time_base;
} ring = {.cur_sector = -1};

static struct cfg_blob cfg;
static bool cfg_loaded;

/* Copy of cfg for readers in other threads (GATT read). */
static struct k_spinlock state_lock;
static struct datalog_state state;

static atomic_t connected;
static atomic_t measuring;
static atomic_t dump_queued;

K_THREAD_STACK_DEFINE(datalog_stack, CONFIG_PHYFOB_DATALOG_STACK_SIZE);
static struct k_work_q datalog_wq;

K_MSGQ_DEFINE(cmd_q, sizeof(struct datalog_cmd_msg), 4, 1);

static void init_work_handler(struct k_work *work);
static void cmd_work_handler(struct k_work *work);
static void tick_work_handler(struct k_work *work);

static K_WORK_DEFINE(init_work, init_work_handler);
static K_WORK_DEFINE(cmd_work, cmd_work_handler);
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_work_handler);

/* --- logger clock -------------------------------------------------------- */

static uint32_t logger_time_at(int64_t uptime_ticks)
{
	return ring.time_base + (uint32_t)(uptime_ticks / CONFIG_SYS_CLOCK_TICKS_PER_SEC);
}

static uint32_t logger_now(void)
{
	return logger_time_at(k_uptime_ticks());
}

/* --- ring buffer --------------------------------------------------------- */

static off_t slot_offset(uint32_t sector, uint32_t slot)
{
	return (off_t)sector * DATALOG_SECTOR_SIZE + (off_t)slot * DATALOG_SLOT_SIZE;
}

/* Sequence number of a sector, or -ENOENT if it holds no valid header. */
static int sector_seq(uint32_t sector, uint32_t *seq)
{
	uint8_t header[DATALOG_SLOT_SIZE];

	if (flash_area_read(ring.fa, slot_offset(sector, 0), header, sizeof(header)) != 0) {
		return -ENOENT;
	}
	return datalog_header_decode(header, seq);
}

/* Start the next sector of the ring with the given sequence number. */
static int ring_advance(uint32_t seq)
{
	uint32_t sector = (uint32_t)(ring.cur_sector + 1) % ring.sectors;
	uint8_t header[DATALOG_SLOT_SIZE];
	int err;

	err = flash_area_erase(ring.fa, slot_offset(sector, 0), DATALOG_SECTOR_SIZE);
	if (err != 0) {
		return err;
	}
	datalog_header_encode(header, seq);
	err = flash_area_write(ring.fa, slot_offset(sector, 0), header, sizeof(header));
	if (err != 0) {
		return err;
	}

	ring.cur_sector = sector;
	ring.seq = seq;
	ring.next_slot = 1;
	return 0;
}

static int ring_append(const uint8_t *record)
{
	int err = 0;

	if (ring.cur_sector < 0 || ring.next_slot >= DATALOG_SLOTS_PER_SECTOR) {
		err = ring_advance(ring.seq + 1);
	}
	if (err == 0) {
		err = flash_area_write(ring.fa, slot_offset(ring.cur_sector, ring.next_slot),
				       record, DATALOG_SLOT_SIZE);
		/* Count the slot as used even if the write failed: a slot
		 * may only be written once between two erases. */
		ring.next_slot++;
	}
	if (err != 0) {
		LOG_ERR("write failed (%d)", err);
	}
	return err;
}

/*
 * Forget all records. Nothing but one sector is erased: the sequence number
 * jumps so far ahead that no older sector can be taken for part of the ring
 * any more (see ring_for_each()).
 */
static int ring_clear(void)
{
	if (ring.cur_sector < 0) {
		return 0;
	}
	return ring_advance(ring.seq + ring.sectors + 1);
}

/*
 * Call fn for every record, oldest first. fn returns false to stop.
 *
 * The sector i steps after the current one is the oldest candidate; it
 * belongs to the ring only if its sequence number is exactly what a ring
 * written without gaps has at that place.
 */
typedef bool (*record_fn)(uint32_t time_s, uint8_t mask, const struct phyfob_sample *sample,
			  void *ctx);

static void ring_for_each(record_fn fn, void *ctx)
{
	static uint8_t chunk[CHUNK_SLOTS * DATALOG_SLOT_SIZE];

	if (ring.cur_sector < 0) {
		return;
	}

	for (uint32_t i = 1; i <= ring.sectors; i++) {
		uint32_t sector = ((uint32_t)ring.cur_sector + i) % ring.sectors;
		uint32_t slots = (i == ring.sectors) ? ring.next_slot : DATALOG_SLOTS_PER_SECTOR;
		uint32_t seq;

		if (sector_seq(sector, &seq) != 0 || seq != ring.seq - (ring.sectors - i)) {
			continue;
		}

		for (uint32_t slot = 1; slot < slots; slot += CHUNK_SLOTS) {
			uint32_t n = MIN(CHUNK_SLOTS, slots - slot);

			if (flash_area_read(ring.fa, slot_offset(sector, slot), chunk,
					    n * DATALOG_SLOT_SIZE) != 0) {
				break;
			}
			for (uint32_t k = 0; k < n; k++) {
				struct phyfob_sample sample;
				uint32_t time_s;
				uint8_t mask;

				/* empty and damaged slots are skipped */
				if (datalog_record_decode(&chunk[k * DATALOG_SLOT_SIZE], &time_s,
							  &mask, &sample) != 0) {
					continue;
				}
				if (!fn(time_s, mask, &sample, ctx)) {
					return;
				}
			}
		}
	}
}

/* Find where writing stopped before the reset. */
static void ring_scan(void)
{
	uint8_t slot_data[DATALOG_SLOT_SIZE];
	uint32_t last_time = 0;
	bool have_time = false;

	ring.cur_sector = -1;
	ring.seq = 0;

	for (uint32_t sector = 0; sector < ring.sectors; sector++) {
		uint32_t seq;

		if (sector_seq(sector, &seq) == 0 && (ring.cur_sector < 0 || seq > ring.seq)) {
			ring.cur_sector = sector;
			ring.seq = seq;
		}
	}
	if (ring.cur_sector < 0) {
		LOG_INF("log is empty");
		return;
	}

	/* Slots are filled in order, so the first empty one ends the data. */
	for (ring.next_slot = 1; ring.next_slot < DATALOG_SLOTS_PER_SECTOR; ring.next_slot++) {
		struct phyfob_sample sample;
		uint32_t time_s;
		uint8_t mask;
		int ret;

		if (flash_area_read(ring.fa, slot_offset(ring.cur_sector, ring.next_slot),
				    slot_data, sizeof(slot_data)) != 0) {
			break;
		}
		ret = datalog_record_decode(slot_data, &time_s, &mask, &sample);
		if (ret == -ENOENT) {
			break;
		}
		if (ret == 0) {
			last_time = time_s;
			have_time = true;
		}
	}

	/* The current sector may hold only its header. The newest record is
	 * then the last one of the sector before. */
	if (!have_time && ring.sectors > 1) {
		uint32_t prev = ((uint32_t)ring.cur_sector + ring.sectors - 1) % ring.sectors;
		uint32_t seq;

		if (sector_seq(prev, &seq) == 0 && seq == ring.seq - 1 &&
		    flash_area_read(ring.fa, slot_offset(prev, DATALOG_SLOTS_PER_SECTOR - 1),
				    slot_data, sizeof(slot_data)) == 0) {
			struct phyfob_sample sample;
			uint8_t mask;

			have_time = datalog_record_decode(slot_data, &last_time, &mask,
							  &sample) == 0;
		}
	}

	ring.time_base = have_time ? last_time + 1 : 0;
	LOG_INF("resuming in sector %d slot %u, seq %u, clock %u s", ring.cur_sector,
		ring.next_slot, ring.seq, ring.time_base);
}

/* --- settings ------------------------------------------------------------ */

static void state_update(void)
{
	k_spinlock_key_t key = k_spin_lock(&state_lock);

	state.running = cfg.running != 0;
	state.mask = cfg.mask;
	state.interval_s = cfg.interval_s;
	state.bthome = cfg.bthome != 0;
	k_spin_unlock(&state_lock, key);
}

void datalog_get_state(struct datalog_state *out)
{
	k_spinlock_key_t key = k_spin_lock(&state_lock);

	*out = state;
	k_spin_unlock(&state_lock, key);
}

static void cfg_save(void)
{
	int err = settings_save_one(SETTING_KEY, &cfg, sizeof(cfg));

	if (err != 0) {
		LOG_ERR("saving the settings failed (%d)", err);
	}
	state_update();
}

static int cfg_setting_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (strcmp(key, "cfg") != 0 || len != sizeof(cfg)) {
		return -ENOENT;
	}
	if (read_cb(cb_arg, &cfg, sizeof(cfg)) != sizeof(cfg)) {
		return -EIO;
	}
	cfg.mask &= LOG_SENSOR_ALL;
	cfg_loaded = true;
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(datalog, "datalog", NULL, cfg_setting_set, NULL, NULL);

/*
 * Firmware v1 kept its logger settings in the external flash at 0xFF000:
 * 16 byte records appended one after the other, the last valid one counts.
 * That address now lies inside the datalog partition and keeps its content
 * until the ring gets there, so the settings of a device that is flashed
 * from v1 to v2 can be taken over once.
 */
#define V1_CFG_ADDRESS 0xFF000
#define V1_CFG_MAGIC   0x4746434dUL /* "MCFG" */
#define V1_CFG_VERSION 1

static bool cfg_import_v1(void)
{
	off_t base = V1_CFG_ADDRESS - ring.fa->fa_off;
	bool found = false;

	if (base < 0 || base + DATALOG_SECTOR_SIZE > ring.fa->fa_size) {
		return false;
	}

	for (uint32_t i = 0; i < DATALOG_SLOTS_PER_SECTOR; i++) {
		uint8_t rec[16];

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

/* --- periodic logging ---------------------------------------------------- */

static void tick_schedule(void)
{
	if (cfg.running && cfg.mask != 0 && cfg.interval_s != 0) {
		k_work_reschedule_for_queue(&datalog_wq, &tick_work, K_SECONDS(cfg.interval_s));
	} else {
		(void)k_work_cancel_delayable(&tick_work);
	}
}

static void tick_work_handler(struct k_work *work)
{
	uint8_t record[DATALOG_SLOT_SIZE];
	struct phyfob_sample sample;

	ARG_UNUSED(work);
	tick_schedule();

	/* While a phone is connected the sensors belong to the live
	 * measurement; logging pauses. */
	if (atomic_get(&connected) || ring.fa == NULL) {
		return;
	}
	if (phyfob_sensor_read_all(cfg.mask, &sample) != 0) {
		return;
	}

	datalog_record_encode(record, logger_now(), cfg.mask, &sample);
	(void)ring_append(record);

	/* record[14]: only the values that were really measured. If every
	 * sensor failed there is nothing to broadcast - and a message with
	 * mask 0 would mean "stop broadcasting". */
	if (cfg.bthome && record[14] != 0) {
		struct bthome_msg msg = {
			.mask = record[14],
			.co2_ppm = sample.co2_ppm,
			.temperature_c = sample.temperature_c,
			.humidity_rh = sample.humidity_rh,
			.pressure_hpa = sample.pressure_hpa,
		};

		(void)zbus_chan_pub(&bthome_chan, &msg, PHYFOB_PUB_TIMEOUT);
	}
}

/* --- readout ------------------------------------------------------------- */

struct dump_ctx {
	uint8_t packet[PACKET_MAX];
	uint16_t fill;
	uint16_t packet_max;
	uint8_t layout_mask;
	uint32_t cutoff;
	uint32_t t0;
	uint32_t sent;
	bool failed;
};

static bool dump_flush(struct dump_ctx *ctx)
{
	if (ctx->fill > 0) {
		int err = ble_gatt_notify(STREAM_DATALOG, ctx->packet, ctx->fill, NOTIFY_TIMEOUT);

		if (err != 0) {
			LOG_WRN("readout aborted (%d)", err);
			ctx->failed = true;
		}
		ctx->fill = 0;
	}
	return !ctx->failed;
}

static bool dump_record(uint32_t time_s, uint8_t mask, const struct phyfob_sample *sample,
			void *arg)
{
	struct dump_ctx *ctx = arg;

	ARG_UNUSED(mask);

	if (time_s < ctx->cutoff) {
		return true;
	}
	/* A record is never split across two notifications. */
	if (ctx->fill + DATALOG_EXPORT_MAX_SIZE > ctx->packet_max && !dump_flush(ctx)) {
		return false;
	}
	/* Seconds relative to the start of the experiment; negative for
	 * everything logged before it. */
	ctx->fill += datalog_record_export(&ctx->packet[ctx->fill], (int32_t)(time_s - ctx->t0),
					   ctx->layout_mask, sample);
	ctx->sent++;
	/* The link dropping or the measurement being stopped ends the readout. */
	return atomic_get(&connected) && atomic_get(&measuring);
}

static void dump(uint16_t max_age_min)
{
	static struct dump_ctx ctx;
	uint32_t now = logger_now();
	uint32_t max_age_s = (uint32_t)max_age_min * 60;
	int64_t started = k_uptime_get();

	/* A readout needs a running measurement: its start is time zero of
	 * the time stamps. (v1 did not check this. phyphox only writes while
	 * a measurement runs, so the app never notices the difference; a
	 * script has to send the run control start first.) */
	if (!atomic_get(&measuring) || cfg.mask == 0 || ring.fa == NULL) {
		return;
	}

	ctx = (struct dump_ctx){
		.packet_max = MIN(PACKET_MAX, ble_gatt_max_payload()),
		.layout_mask = cfg.mask,
		/* 0 minutes means "everything" */
		.cutoff = (max_age_min != 0 && now > max_age_s) ? now - max_age_s : 0,
		.t0 = logger_time_at(app_time_get_t0()),
	};
	if (ctx.packet_max < DATALOG_EXPORT_MAX_SIZE) {
		return;
	}

	ring_for_each(dump_record, &ctx);
	(void)dump_flush(&ctx);
	LOG_INF("readout %s: %u records in %d ms", ctx.failed ? "aborted" : "done", ctx.sent,
		(int)(k_uptime_get() - started));
}

#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
/* Fill the log with made-up records as if the logger had run for n
 * intervals up to now. Lets a full readout be tested within seconds. */
static void test_fill(uint16_t n)
{
	uint32_t now = logger_now();
	uint32_t step = cfg.interval_s ? cfg.interval_s : 1;

	for (uint32_t i = 0; i < n; i++) {
		uint8_t record[DATALOG_SLOT_SIZE];
		uint32_t back = (n - 1 - i) * step;
		struct phyfob_sample sample = {
			.co2_ppm = 400.0f + (float)(i % 600),
			.temperature_c = 20.0f + (float)(i % 50) / 10.0f,
			.humidity_rh = 40.0f + (float)(i % 30),
			.pressure_hpa = 1000.0f + (float)(i % 20) / 10.0f,
		};

		datalog_record_encode(record, now > back ? now - back : 0, LOG_SENSOR_ALL, &sample);
		if (ring_append(record) != 0) {
			break;
		}
	}
}
#endif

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
	case DATALOG_CMD_TEST_FILL:
		return IS_ENABLED(CONFIG_PHYFOB_DATALOG_TEST_FILL) ? 0 : -EINVAL;
	default:
		return -EINVAL;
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
			/* Unlike v1 a new sensor selection does not erase the
			 * log: every record says which values it holds. */
			cfg.mask = cmd.mask;
			cfg.interval_s = cmd.param ? cmd.param : DEFAULT_INTERVAL_S;
			cfg.running = 1;
			cfg_save();
			tick_schedule();
			break;
		case DATALOG_CMD_STOP:
			cfg.running = 0;
			cfg_save();
			tick_schedule();
			break;
		case DATALOG_CMD_DUMP:
			dump(cmd.param);
			atomic_set(&dump_queued, 0);
			break;
		case DATALOG_CMD_ERASE:
			(void)ring_clear();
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
#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
		case DATALOG_CMD_TEST_FILL:
			test_fill(cmd.param);
			break;
#endif
		default:
			break;
		}
	}
}

/* --- zbus listeners ------------------------------------------------------ */

static void datalog_cmd_cb(const struct zbus_channel *chan)
{
	const struct datalog_cmd_msg *msg = zbus_chan_const_msg(chan);

	/* A second readout request while one is queued or running would
	 * only send everything twice. */
	if (msg->cmd == DATALOG_CMD_DUMP && !atomic_cas(&dump_queued, 0, 1)) {
		return;
	}
	if (k_msgq_put(&cmd_q, msg, K_NO_WAIT) != 0) {
		if (msg->cmd == DATALOG_CMD_DUMP) {
			atomic_set(&dump_queued, 0);
		}
		return;
	}
	k_work_submit_to_queue(&datalog_wq, &cmd_work);
}

static void conn_state_cb(const struct zbus_channel *chan)
{
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);

	atomic_set(&connected, msg->connected);
}

static void run_ctrl_cb(const struct zbus_channel *chan)
{
	const struct run_ctrl_msg *msg = zbus_chan_const_msg(chan);

	atomic_set(&measuring, msg->running);
}

ZBUS_LISTENER_DEFINE(datalog_cmd_lis, datalog_cmd_cb);
ZBUS_LISTENER_DEFINE(datalog_conn_lis, conn_state_cb);
ZBUS_LISTENER_DEFINE(datalog_run_lis, run_ctrl_cb);

ZBUS_CHAN_ADD_OBS(datalog_cmd_chan, datalog_cmd_lis, 0);
ZBUS_CHAN_ADD_OBS(conn_state_chan, datalog_conn_lis, 0);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, datalog_run_lis, 0);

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
	state_update();
	tick_schedule();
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
