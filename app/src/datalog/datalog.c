/*
 * Standalone data logger.
 *
 * While no phone is connected the logger wakes up at a fixed interval, takes
 * one reading of the selected sensors and appends it to a ring buffer in the
 * external flash. A phone can later read the log out ("dump").
 *
 * Ring buffer (byte formats: datalog_record.h)
 *   The partition is used sector by sector. Before a sector is written it is
 *   erased and gets a segment header with a sequence number one higher than
 *   that of the sector before. After a reset the sector with the highest
 *   sequence number is the one in use, and the first empty slot in it is
 *   where writing continues - nothing has to be remembered anywhere else,
 *   and the log survives resets and firmware updates. When the ring is full,
 *   the oldest sector is the next one to be erased.
 *
 * Time
 *   Records carry no time. A segment header says when the first record
 *   behind it was taken and how far apart the records are; a new header is
 *   written whenever that no longer holds (first record after a reset, other
 *   interval or selection, a pause while a phone was connected).
 *
 *   The device has no real-time clock. The "logger clock" in the headers
 *   runs with the uptime and, after a reset, carries on where the last
 *   stored record left off. It is exact within one power cycle ("session");
 *   how long the device was without power it cannot know.
 *
 *   phyphox sends the wall-clock time with every event. The first one of a
 *   session is stored in a segment header and dates all records of that
 *   session, also those taken before. A readout uses it to put the sessions
 *   at their real distance. A session that never saw a phone is placed right
 *   before the session that follows it.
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
/* Slots are read from flash in chunks of this many. */
#define CHUNK_SLOTS    16

#define TICKS_PER_S CONFIG_SYS_CLOCK_TICKS_PER_SEC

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
	/* next free slot in cur_sector */
	uint16_t next_slot;
	/* sequence number of cur_sector */
	uint32_t seq;
	/* logger clock at boot [s] */
	uint32_t time_base;
	/* number of this power cycle */
	uint16_t session;
	/* a header of this session is in the ring */
	bool session_logged;
	/* the records that follow belong to the header in "seg" */
	bool seg_open;
	/* the header written last */
	struct datalog_segment seg;
	/* slots used behind it */
	uint32_t seg_count;
} ring = {.cur_sector = -1};

/* Wall-clock time of this session: Unix time = logger clock + offset. */
static struct {
	bool valid;
	uint32_t offset;
} utc;

static struct cfg_blob cfg;
static bool cfg_loaded;

/* Copy of cfg for readers in other threads (GATT read). */
static struct k_spinlock state_lock;
static struct datalog_state state;

static atomic_t connected;
static atomic_t measuring;
static atomic_t dump_queued;

/* The time a client sent, waiting for sync_work. */
static struct k_spinlock sync_lock;
static struct time_sync_msg sync_pending;

K_THREAD_STACK_DEFINE(datalog_stack, CONFIG_PHYFOB_DATALOG_STACK_SIZE);
static struct k_work_q datalog_wq;

K_MSGQ_DEFINE(cmd_q, sizeof(struct datalog_cmd_msg), 4, 1);

static void init_work_handler(struct k_work *work);
static void cmd_work_handler(struct k_work *work);
static void sync_work_handler(struct k_work *work);
static void tick_work_handler(struct k_work *work);

static K_WORK_DEFINE(init_work, init_work_handler);
static K_WORK_DEFINE(cmd_work, cmd_work_handler);
static K_WORK_DEFINE(sync_work, sync_work_handler);
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_work_handler);

/* Uptime ticks at which the next record is due. */
static int64_t tick_due;

/* --- logger clock -------------------------------------------------------- */

static uint32_t logger_time_at(int64_t uptime_ticks)
{
	return ring.time_base + (uint32_t)(uptime_ticks / TICKS_PER_S);
}

static uint32_t logger_now(void)
{
	return logger_time_at(k_uptime_ticks());
}

/* --- ring buffer: writing ------------------------------------------------ */

static off_t slot_offset(uint32_t sector, uint32_t slot)
{
	return (off_t)sector * DATALOG_SECTOR_SIZE + (off_t)slot * DATALOG_SLOT_SIZE;
}

/*
 * Write a segment header for records that start at clock_s.
 *
 * It goes into the sector in use if that has room for it and at least one
 * record, otherwise the next sector of the ring is started (seq_step = 1).
 * A larger seq_step always starts a new sector, see ring_clear().
 */
static int segment_begin(uint32_t clock_s, uint16_t interval_s, uint8_t mask, uint32_t seq_step)
{
	bool advance = seq_step > 1 || ring.cur_sector < 0 ||
		       ring.next_slot + DATALOG_SEGMENT_SLOTS >= DATALOG_SLOTS_PER_SECTOR;
	uint32_t sector = advance ? (uint32_t)(ring.cur_sector + 1) % ring.sectors
				  : (uint32_t)ring.cur_sector;
	uint16_t slot = advance ? 0 : ring.next_slot;
	struct datalog_segment seg = {
		.seq = advance ? ring.seq + seq_step : ring.seq,
		.session = ring.session,
		.interval_s = interval_s,
		.mask = mask,
		.utc_valid = utc.valid,
		.clock_s = clock_s,
		.utc_s = utc.valid ? clock_s + utc.offset : 0,
	};
	uint8_t raw[DATALOG_SEGMENT_SIZE];
	int err;

	ring.seg_open = false;

	if (advance) {
		err = flash_area_erase(ring.fa, slot_offset(sector, 0), DATALOG_SECTOR_SIZE);
		if (err != 0) {
			return err;
		}
	}
	datalog_segment_encode(raw, &seg);
	err = flash_area_write(ring.fa, slot_offset(sector, slot), raw, sizeof(raw));
	if (advance) {
		if (err != 0) {
			/* The sector stays erased and is tried again next time. */
			return err;
		}
		ring.cur_sector = sector;
		ring.seq = seg.seq;
		ring.next_slot = DATALOG_SEGMENT_SLOTS;
	} else {
		/* Count the slots as used even if the write failed: a slot
		 * may only be written once between two erases. */
		ring.next_slot += DATALOG_SEGMENT_SLOTS;
		if (err != 0) {
			return err;
		}
	}

	ring.seg = seg;
	ring.seg_count = 0;
	ring.seg_open = true;
	ring.session_logged = true;
	return 0;
}

/*
 * Append one record taken at clock_s. A segment header is put in front of
 * it unless the record is the next one on the raster of the open segment.
 */
static int log_append(uint32_t clock_s, uint16_t interval_s, uint8_t mask,
		      const struct phyfob_sample *sample, uint8_t *stored_mask)
{
	uint8_t record[DATALOG_SLOT_SIZE];
	int err = 0;

	*stored_mask = datalog_record_encode(record, mask, sample);

	if (!ring.seg_open || ring.next_slot >= DATALOG_SLOTS_PER_SECTOR ||
	    ring.seg.interval_s != interval_s || ring.seg.mask != mask ||
	    ring.seg.utc_valid != utc.valid ||
	    clock_s != ring.seg.clock_s + ring.seg_count * interval_s) {
		err = segment_begin(clock_s, interval_s, mask, 1);
	}
	if (err == 0) {
		err = flash_area_write(ring.fa, slot_offset(ring.cur_sector, ring.next_slot),
				       record, sizeof(record));
		/* Used even if the write failed, see segment_begin(). A reader
		 * finds a damaged slot there and counts it as a record without
		 * values, so the times of the records behind it stay right. */
		ring.next_slot++;
		ring.seg_count++;
	}
	if (err != 0) {
		LOG_ERR("write failed (%d)", err);
	}
	return err;
}

/*
 * Forget all records. Nothing but one sector is erased: the sequence number
 * jumps so far ahead that no older sector can be taken for part of the ring
 * any more (see ring_sector()).
 */
static int ring_clear(void)
{
	if (ring.cur_sector < 0) {
		return 0;
	}
	return segment_begin(logger_now(), cfg.interval_s, cfg.mask, ring.sectors + 1);
}

/* --- ring buffer: reading ------------------------------------------------ */

/* Reads the slots of one sector in order. */
struct cursor {
	uint32_t sector;
	/* next slot to look at */
	uint16_t slot;
	/* slots of the sector that may hold data */
	uint16_t end;
	/* what buf holds */
	uint16_t buf_slot;
	uint16_t buf_n;
	uint8_t buf[CHUNK_SLOTS * DATALOG_SLOT_SIZE];
};

enum item {
	/* no more data in this sector */
	ITEM_END,
	ITEM_SEGMENT,
	ITEM_RECORD,
	/* a damaged slot where a record was to be */
	ITEM_GAP,
	/* a damaged segment header */
	ITEM_BROKEN,
};

/* Used on the datalog work queue only: one for walking the ring, one for
 * looking ahead while doing so. */
static struct cursor cur_main;
static struct cursor cur_ahead;

static void cursor_open(struct cursor *c, uint32_t sector, uint16_t slot, uint16_t end)
{
	c->sector = sector;
	c->slot = slot;
	c->end = end;
	c->buf_slot = 0;
	c->buf_n = 0;
}

/* The next "count" slots, or NULL if the sector has no more. */
static const uint8_t *cursor_peek(struct cursor *c, uint16_t count)
{
	if (c->slot + count > c->end) {
		return NULL;
	}
	if (c->slot < c->buf_slot || c->slot + count > c->buf_slot + c->buf_n) {
		uint16_t n = MIN(CHUNK_SLOTS, c->end - c->slot);

		c->buf_n = 0;
		if (flash_area_read(ring.fa, slot_offset(c->sector, c->slot), c->buf,
				    n * DATALOG_SLOT_SIZE) != 0) {
			return NULL;
		}
		c->buf_slot = c->slot;
		c->buf_n = n;
	}
	return &c->buf[(c->slot - c->buf_slot) * DATALOG_SLOT_SIZE];
}

/* Read what the cursor points at and step over it. */
static enum item cursor_next(struct cursor *c, struct datalog_segment *seg,
			     struct phyfob_sample *sample)
{
	const uint8_t *p = cursor_peek(c, 1);

	if (p == NULL) {
		return ITEM_END;
	}
	if (datalog_slot_is_segment(p)) {
		p = cursor_peek(c, DATALOG_SEGMENT_SLOTS);
		if (p != NULL && datalog_segment_decode(p, seg) == 0) {
			c->slot += DATALOG_SEGMENT_SLOTS;
			return ITEM_SEGMENT;
		}
		/* Power was lost while the header was written. All its slots
		 * count as used; the writer puts a new header behind them. */
		c->slot = MIN(c->slot + DATALOG_SEGMENT_SLOTS, c->end);
		return ITEM_BROKEN;
	}
	switch (datalog_record_decode(p, sample)) {
	case 0:
		c->slot++;
		return ITEM_RECORD;
	case -ENOENT:
		/* Slots are filled in order, so the first empty one ends the data. */
		return ITEM_END;
	default:
		c->slot++;
		return ITEM_GAP;
	}
}

/*
 * The sector i steps after the one in use (1 = oldest candidate,
 * ring.sectors = the one in use itself).
 *
 * It belongs to the ring only if its sequence number is exactly what a ring
 * written without gaps has at that place.
 */
static bool ring_sector(uint32_t i, uint32_t *sector, uint16_t *end, struct datalog_segment *first)
{
	uint8_t raw[DATALOG_SEGMENT_SIZE];
	struct datalog_segment seg;

	*sector = ((uint32_t)ring.cur_sector + i) % ring.sectors;
	*end = (i == ring.sectors) ? ring.next_slot : DATALOG_SLOTS_PER_SECTOR;

	if (flash_area_read(ring.fa, slot_offset(*sector, 0), raw, sizeof(raw)) != 0 ||
	    datalog_segment_decode(raw, &seg) != 0 || seg.seq != ring.seq - (ring.sectors - i)) {
		return false;
	}
	if (first != NULL) {
		*first = seg;
	}
	return true;
}

/* Find where writing stopped before the reset. */
static void ring_scan(void)
{
	struct datalog_segment seg = {0};
	struct phyfob_sample sample;
	uint8_t raw[DATALOG_SEGMENT_SIZE];
	uint32_t count = 0;
	enum item item;

	ring.cur_sector = -1;
	ring.seq = 0;

	for (uint32_t sector = 0; sector < ring.sectors; sector++) {
		if (flash_area_read(ring.fa, slot_offset(sector, 0), raw, sizeof(raw)) == 0 &&
		    datalog_segment_decode(raw, &seg) == 0 &&
		    (ring.cur_sector < 0 || seg.seq > ring.seq)) {
			ring.cur_sector = sector;
			ring.seq = seg.seq;
		}
	}
	if (ring.cur_sector < 0) {
		LOG_INF("log is empty");
		return;
	}

	/* The header written last and the number of slots used behind it say
	 * how far the logger clock had come. */
	cursor_open(&cur_main, ring.cur_sector, 0, DATALOG_SLOTS_PER_SECTOR);
	while ((item = cursor_next(&cur_main, &seg, &sample)) != ITEM_END) {
		count = (item == ITEM_SEGMENT) ? 0 : count + 1;
	}

	ring.next_slot = cur_main.slot;
	ring.time_base = seg.clock_s + count * seg.interval_s;
	ring.session = seg.session + 1;
	LOG_INF("resuming in sector %d slot %u, seq %u, session %u, clock %u s", ring.cur_sector,
		ring.next_slot, ring.seq, ring.session, ring.time_base);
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

/* --- periodic logging ---------------------------------------------------- */

/* (Re)start the raster of the records: the first one is due one interval
 * from now. */
static void tick_start(void)
{
	if (cfg.running && cfg.mask != 0 && cfg.interval_s != 0) {
		tick_due = k_uptime_ticks() + (int64_t)cfg.interval_s * TICKS_PER_S;
		k_work_reschedule_for_queue(&datalog_wq, &tick_work, K_TIMEOUT_ABS_TICKS(tick_due));
	} else {
		(void)k_work_cancel_delayable(&tick_work);
	}
}

static void tick_work_handler(struct k_work *work)
{
	int64_t step = (int64_t)cfg.interval_s * TICKS_PER_S;
	int64_t now = k_uptime_ticks();
	int64_t due = tick_due;
	struct phyfob_sample sample;
	uint8_t stored_mask;

	ARG_UNUSED(work);

	if (!cfg.running || cfg.mask == 0 || step == 0) {
		return;
	}

	/* The records lie on a fixed raster, not "one interval after the last
	 * one was done": their times are calculated from their position. If
	 * this run comes late by whole intervals, those points are left out
	 * and log_append() starts a new segment. */
	if (now > due) {
		due += (now - due) / step * step;
	}
	tick_due = due + step;
	k_work_reschedule_for_queue(&datalog_wq, &tick_work, K_TIMEOUT_ABS_TICKS(tick_due));

	/* While a phone is connected the sensors belong to the live
	 * measurement; logging pauses. */
	if (atomic_get(&connected) || ring.fa == NULL) {
		return;
	}
	if (phyfob_sensor_read_all(cfg.mask, &sample) != 0) {
		return;
	}

	(void)log_append(logger_time_at(due), cfg.interval_s, cfg.mask, &sample, &stored_mask);

	/* Only the values that were really measured. If every sensor failed
	 * there is nothing to broadcast - and a message with mask 0 would
	 * mean "stop broadcasting". */
	if (cfg.bthome && stored_mask != 0) {
		struct bthome_msg msg = {
			.mask = stored_mask,
			.co2_ppm = sample.co2_ppm,
			.temperature_c = sample.temperature_c,
			.humidity_rh = sample.humidity_rh,
			.pressure_hpa = sample.pressure_hpa,
		};

		(void)zbus_chan_pub(&bthome_chan, &msg, PHYFOB_PUB_TIMEOUT);
	}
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

	/* Store it right away, not with the next record: there may be none
	 * before the next reset. */
	if (ring.session_logged) {
		uint32_t next = ring.seg_open
					? ring.seg.clock_s + ring.seg_count * ring.seg.interval_s
					: logger_now();

		(void)segment_begin(next, ring.seg.interval_s, ring.seg.mask, 1);
	}
}

/* --- readout ------------------------------------------------------------- */

struct dump_ctx {
	uint8_t packet[PACKET_MAX];
	uint16_t fill;
	uint16_t packet_max;
	uint8_t layout_mask;
	/* Times are seconds on the logger clock of this session. */
	int64_t cutoff;
	int64_t t0;
	uint32_t sent;
	bool failed;
};

/*
 * What a look ahead found: every segment in front of position (i, slot)
 * that does not know the wall-clock time itself is shifted by "shift".
 */
static struct {
	bool valid;
	uint32_t i;
	uint16_t slot;
	int32_t shift;
} ahead;

/* Seconds by which the records of a dated segment of an earlier session
 * have to be moved on the logger clock to lie at their real distance. */
static int32_t utc_shift(const struct datalog_segment *seg)
{
	return (int32_t)((seg->utc_s - seg->clock_s) - utc.offset);
}

/*
 * Find the next header that knows the wall-clock time, starting behind a
 * header of the given session at slot "slot" of ring sector i.
 *
 * A session without that knowledge is placed right before the session after
 * it, so it gets the shift of the next dated session; with none up to the
 * records of the running session it stays where the logger clock puts it.
 */
static void look_ahead(uint32_t i, uint16_t slot, uint16_t session)
{
	struct datalog_segment seg;
	struct phyfob_sample sample;
	uint32_t sector;
	uint16_t end;
	enum item item;

	ahead.valid = true;
	ahead.i = UINT32_MAX;
	ahead.slot = 0;
	ahead.shift = 0;

	while (i <= ring.sectors) {
		/* If the session goes on in the next sector, the rest of this
		 * one need not be read: had the time become known here, the
		 * header of the next sector would say so. */
		if (i < ring.sectors && ring_sector(i + 1, &sector, &end, &seg) &&
		    seg.session == session) {
			if (seg.utc_valid) {
				ahead.i = i + 1;
				ahead.shift = utc_shift(&seg);
				return;
			}
			i++;
			slot = DATALOG_SEGMENT_SLOTS;
			continue;
		}

		if (ring_sector(i, &sector, &end, NULL)) {
			cursor_open(&cur_ahead, sector, slot, end);
			while ((item = cursor_next(&cur_ahead, &seg, &sample)) != ITEM_END) {
				if (item != ITEM_SEGMENT) {
					continue;
				}
				if (seg.session == ring.session) {
					return;
				}
				if (seg.utc_valid) {
					ahead.i = i;
					ahead.slot = cur_ahead.slot - DATALOG_SEGMENT_SLOTS;
					ahead.shift = utc_shift(&seg);
					return;
				}
				session = seg.session;
			}
		}
		i++;
		slot = 0;
	}
}

/* Shift for the records behind the header at slot "slot" of ring sector i. */
static int32_t segment_shift(uint32_t i, uint16_t slot, const struct datalog_segment *seg)
{
	/* Records of this session are exact on the uptime. And without the
	 * wall-clock time of now, that of earlier sessions is of no use. */
	if (!utc.valid || seg->session == ring.session) {
		return 0;
	}
	if (seg->utc_valid) {
		return utc_shift(seg);
	}
	if (!ahead.valid || i > ahead.i || (i == ahead.i && slot >= ahead.slot)) {
		look_ahead(i, slot + DATALOG_SEGMENT_SLOTS, seg->session);
	}
	return ahead.shift;
}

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

/* Send one record; false ends the readout. */
static bool dump_record(struct dump_ctx *ctx, int64_t time_s, const struct phyfob_sample *sample)
{
	if (time_s < ctx->cutoff) {
		return true;
	}
	/* A record is never split across two notifications. */
	if (ctx->fill + DATALOG_EXPORT_MAX_SIZE > ctx->packet_max && !dump_flush(ctx)) {
		return false;
	}
	/* Seconds relative to the start of the experiment; negative for
	 * everything logged before it. */
	ctx->fill += datalog_record_export(&ctx->packet[ctx->fill],
					   (int32_t)CLAMP(time_s - ctx->t0, INT32_MIN, INT32_MAX),
					   ctx->layout_mask, sample);
	ctx->sent++;
	/* The link dropping or the measurement being stopped ends the readout. */
	return atomic_get(&connected) && atomic_get(&measuring);
}

static void dump(uint16_t max_age_min)
{
	static struct dump_ctx ctx;
	int64_t now = logger_now();
	int64_t started = k_uptime_get();
	bool go_on = true;

	/* A readout needs a running measurement: its start is time zero of
	 * the time stamps. (v1 did not check this. phyphox only writes while
	 * a measurement runs, so the app never notices the difference; a
	 * script has to send the run control start first.) */
	if (!atomic_get(&measuring) || cfg.mask == 0 || ring.fa == NULL || ring.cur_sector < 0) {
		return;
	}

	ctx = (struct dump_ctx){
		.packet_max = MIN(PACKET_MAX, ble_gatt_max_payload()),
		.layout_mask = cfg.mask,
		/* 0 minutes means "everything" */
		.cutoff = (max_age_min != 0) ? now - (int64_t)max_age_min * 60 : INT64_MIN,
		.t0 = logger_time_at(app_time_get_t0()),
	};
	if (ctx.packet_max < DATALOG_EXPORT_MAX_SIZE) {
		return;
	}
	ahead.valid = false;

	/* oldest sector first */
	for (uint32_t i = 1; i <= ring.sectors && go_on; i++) {
		struct datalog_segment seg = {0};
		struct phyfob_sample sample;
		bool seg_ok = false;
		uint32_t pos = 0;
		int32_t shift = 0;
		uint32_t sector;
		uint16_t end;
		enum item item;

		if (!ring_sector(i, &sector, &end, NULL)) {
			continue;
		}
		cursor_open(&cur_main, sector, 0, end);

		while (go_on && (item = cursor_next(&cur_main, &seg, &sample)) != ITEM_END) {
			switch (item) {
			case ITEM_SEGMENT:
				shift = segment_shift(i, cur_main.slot - DATALOG_SEGMENT_SLOTS, &seg);
				seg_ok = true;
				pos = 0;
				break;
			case ITEM_BROKEN:
				seg_ok = false;
				break;
			case ITEM_RECORD:
				if (seg_ok) {
					go_on = dump_record(&ctx,
							    (int64_t)seg.clock_s +
								    (int64_t)pos * seg.interval_s + shift,
							    &sample);
				}
				pos++;
				break;
			default:
				/* a damaged slot still stands for one interval */
				pos++;
				break;
			}
		}
	}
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
	uint32_t span = (n > 0) ? (n - 1) * step : 0;
	uint32_t first;

	/* A logger clock that has not run that long yet is put forward. */
	if (now < span) {
		ring.time_base += span - now;
		utc.offset -= span - now;
		now = span;
	}
	first = now - span;

	for (uint32_t i = 0; i < n; i++) {
		struct phyfob_sample sample = {
			.co2_ppm = 400.0f + (float)(i % 600),
			.temperature_c = 20.0f + (float)(i % 50) / 10.0f,
			.humidity_rh = 40.0f + (float)(i % 30),
			.pressure_hpa = 1000.0f + (float)(i % 20) / 10.0f,
		};
		uint8_t stored_mask;

		if (log_append(first + i * step, step, LOG_SENSOR_ALL, &sample, &stored_mask) != 0) {
			break;
		}
	}
	/* Whatever is logged next is not part of the made-up series. */
	ring.seg_open = false;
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
			 * log: every segment says which values it holds. */
			cfg.mask = cmd.mask;
			cfg.interval_s = cmd.param ? cmd.param : DEFAULT_INTERVAL_S;
			cfg.running = 1;
			cfg_save();
			tick_start();
			break;
		case DATALOG_CMD_STOP:
			cfg.running = 0;
			cfg_save();
			tick_start();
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
	state_update();
	tick_start();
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
