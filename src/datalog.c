/*
 * Data logger.
 *
 * While no phone is connected the fob logs in one of two modes into a ring
 * buffer in the external flash; a phone reads the log out later.
 *
 * - Environment: every interval one reading of CO2, temperature, humidity
 *   and pressure (the sensors are read on the system work queue, like the
 *   live measurement, and handed over here).
 * - Motion: acceleration and/or angular rate of the LSM6DSR at 12.5-208 Hz,
 *   collected in the sensor's FIFO. A recording is armed by a command over
 *   a connection, begins when the phone disconnects (after an optional
 *   delay) and ends when a phone connects again, after
 *   CONFIG_PHYFOB_MOTIONLOG_AUTOSTOP_MIN minutes or with a reset.
 *
 * Only one mode at a time: switching erases the ring.
 *
 * Ring buffer (byte formats: datalog_record.h, motionlog_record.h)
 *   The partition is used sector by sector. Before a sector is written it is
 *   erased and gets a header with a sequence number one higher than that of
 *   the sector before. After a reset the sector with the highest sequence
 *   number is the one in use - nothing has to be remembered anywhere else,
 *   and the log survives resets and firmware updates. When the ring is full,
 *   the oldest sector is the next one to be erased. Environment sectors hold
 *   segment headers and 10-byte records (format 2 of the rework branch),
 *   motion sectors one header and raw samples.
 *
 *   The last sector of the partition is not part of the ring: it holds the
 *   settings (see cfg_save()). The partition table is unchanged since 1.1.0,
 *   so the MCUboot secondary slot behind it does not move.
 *
 * Time
 *   Records carry no time. A header says when the first record behind it
 *   was taken and how far apart the records are. The "logger clock" runs with
 *   the uptime and, after a reset, carries on where the last stored record
 *   left off. It is exact within one power cycle ("session"); how long the
 *   device was without power it cannot know. phyphox sends the wall-clock
 *   time with its events; the first one of a session dates the session.
 *
 * Everything that touches the ring runs on the datalog work queue, one job
 * at a time, so no locking is needed around it.
 */

#include "datalog.h"
#include "datalog_record.h"
#include "motionlog_record.h"

/* brings the sensor drivers along */
#include "ble.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>
#include <pm_config.h>

#define TICKS_PER_S CONFIG_SYS_CLOCK_TICKS_PER_SEC
#define NS_PER_S    1000000000LL

/* Logging interval used when a start command gives none (as in 1.1.x). */
#define DEFAULT_INTERVAL_S 30

#define STACK_SIZE     1536
#define PACKET_MAX     244
#define DUMP_IN_FLIGHT 4
/* environment slots read from flash at a time */
#define CHUNK_SLOTS    16

/* --- settings sector ------------------------------------------------------
 *
 * 16-byte records appended one after the other; per kind the last valid one
 * counts. The sector is erased only once it is full, then every kind is
 * written again.
 *
 * "MCFG" version 1 (since 1.1.0, unchanged): magic u32, version u8, mask u8,
 * interval u16, running u8, bthome u8, 2 reserved, crc32 over bytes 0-11.
 * "MIMU" version 1 (since 1.2.0): magic u32, version u8, mode u8, sensors
 * u8, odr u8, ranges u8 (acc bits 0-3, gyro bits 4-7), delay u16, reserved
 * u8, crc32 over bytes 0-11. Firmware 1.1.x skips it as an invalid record.
 */
#define CFG_SLOT_SIZE 16
#define CFG_SLOTS     (DATALOG_SECTOR_SIZE / CFG_SLOT_SIZE)
#define CFG_MAGIC     0x4746434dUL /* "MCFG" */
#define CFG_VERSION   1
#define MIMU_MAGIC    0x554d494dUL /* "MIMU" */
#define MIMU_VERSION  1

/* --- motion logging ------------------------------------------------------- */

/* FIFO watermark in words (one word = one sensor, one sample). 128 words of
 * the 512 the FIFO holds: at 208 Hz with both sensors a readout every ~0.3 s,
 * with ~0.8 s left for a sector erase. */
#define MOTION_WATERMARK  128
/* FIFO words per SPI batch */
#define MOTION_RAW_WORDS  24
/* samples are collected here before they are written; a multiple of 6 and 12 */
#define MOTION_BUF_SIZE   252
/* Samples dropped after the start, see LSM_DISCARD_AFTER_ENABLE in
 * lsm6dsr.c. The gyroscope needs longer: its first ~40 ms read up to
 * several 100 dps at rest (seen on A14 at 208 Hz; turn-on time in the
 * datasheet 70 ms), so with it the first MOTION_GYRO_SETTLE_NS go. */
#define MOTION_DISCARD       2
#define MOTION_GYRO_SETTLE_NS 80000000LL
/* a period is only measured over at least this many samples */
#define MOTION_PERIOD_MIN 64

#define AUTOSTOP_MIN CONFIG_PHYFOB_MOTIONLOG_AUTOSTOP_MIN

enum sector_kind {
	SEC_NONE,
	SEC_ENV,
	SEC_MOTION,
};

static struct {
	uint8_t mask;
	uint16_t interval_s;
	bool running;
	bool bthome;
	uint8_t mode;
	uint8_t sensors;
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
	uint16_t delay_s;
} cfg;

static uint32_t cfg_base;
static uint32_t cfg_next_slot;
static uint8_t stored_env[CFG_SLOT_SIZE];
static uint8_t stored_mimu[CFG_SLOT_SIZE];
static bool have_env;
static bool have_mimu;

static struct {
	const struct flash_area *fa;
	uint32_t sectors;
	/* sector being written, -1 while the log is empty */
	int32_t cur_sector;
	enum sector_kind cur_kind;
	/* next free slot in cur_sector (environment) */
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
	/* the environment header written last */
	struct datalog_segment seg;
	/* slots used behind it */
	uint32_t seg_count;
	/* header of cur_sector if it is a motion sector, and its utc field is written */
	struct motion_sector msec;
	bool msec_utc;
	/* number of the newest motion recording */
	uint16_t last_rec;
	/* the ring has been scanned */
	bool ready;
} ring = {.cur_sector = -1};

/* Wall-clock time of this session: Unix time = logger clock + offset. */
static struct {
	bool valid;
	uint32_t offset;
} utc;

/* motion recording, datalog work queue only */
static struct {
	uint8_t state;
	uint8_t end_reason;
	uint8_t sensors;
	uint8_t nsens;
	uint8_t sample_size;
	uint16_t spp;
	uint16_t rec;
	int8_t freq_fine;
	uint32_t period_ns;
	/* flags for the next sector */
	bool first_pending;
	bool gap_pending;
	/* the period has been measured, not just estimated */
	bool period_measured;
	/* sector being filled */
	bool sector_open;
	uint32_t sector;
	/* its header waits for a measured period; FIFO sample of its first
	 * value, its sequence number and flags */
	bool hdr_pending;
	uint32_t sec_p0;
	uint32_t sec_seq;
	uint8_t sec_flags;
	uint16_t sec_count;
	uint16_t sec_written;
	uint8_t buf[MOTION_BUF_SIZE];
	uint16_t buf_fill;
	/* FIFO words read since the start */
	uint32_t words;
	uint8_t discard;
	/* sample being put together from its words */
	uint8_t asm_have;
	uint8_t asm_cnt;
	uint8_t asm_buf[12];
	/* time of sample anchor_p [ns of uptime], and the first anchor for the period */
	bool anchor_valid;
	int64_t anchor_ns;
	uint32_t anchor_p;
	bool base_valid;
	int64_t base_ns;
	uint32_t base_p;
} mot;

/* what the readout of the newest motion recording would give */
static struct {
	uint32_t samples;
	uint16_t recordings;
	uint32_t utc_start;
	uint32_t duration_ms;
	uint8_t flags;
	uint32_t period_ns;
} summary;

static struct k_spinlock state_lock;
static struct datalog_state state;

static atomic_t connected;
static atomic_t conn_seq;
static atomic_t dump_queued;

static struct k_spinlock irq_lock;
static int64_t irq_ticks;
static bool irq_fresh;

static struct k_spinlock sync_lock;
static int64_t sync_utc_ms;
static int64_t sync_ticks;

K_THREAD_STACK_DEFINE(datalog_stack, STACK_SIZE);
static struct k_work_q datalog_wq;

struct cmd_msg {
	uint8_t b[8];
};
K_MSGQ_DEFINE(cmd_q, sizeof(struct cmd_msg), 4, 1);

struct env_msg {
	int64_t due;
	struct datalog_sample sample;
	uint16_t interval_s;
	uint8_t mask;
};
K_MSGQ_DEFINE(env_q, sizeof(struct env_msg), 2, 4);

static void init_work_handler(struct k_work *work);
static void cmd_work_handler(struct k_work *work);
static void conn_work_handler(struct k_work *work);
static void sync_work_handler(struct k_work *work);
static void append_work_handler(struct k_work *work);
static void fifo_work_handler(struct k_work *work);
static void start_work_handler(struct k_work *work);
static void autostop_work_handler(struct k_work *work);
static void tick_work_handler(struct k_work *work);

static K_WORK_DEFINE(init_work, init_work_handler);
static K_WORK_DEFINE(cmd_work, cmd_work_handler);
static K_WORK_DEFINE(conn_work, conn_work_handler);
static K_WORK_DEFINE(sync_work, sync_work_handler);
static K_WORK_DEFINE(append_work, append_work_handler);
static K_WORK_DEFINE(fifo_work, fifo_work_handler);
static K_WORK_DELAYABLE_DEFINE(start_work, start_work_handler);
static K_WORK_DELAYABLE_DEFINE(autostop_work, autostop_work_handler);
/* system work queue */
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_work_handler);

/* --- logger clock -------------------------------------------------------- */

static uint32_t logger_time_at(int64_t uptime_ticks)
{
	return ring.time_base + (uint32_t)(uptime_ticks / TICKS_PER_S);
}

static uint32_t logger_now(void)
{
	return logger_time_at(k_uptime_ticks());
}

/* logger clock [ns] of a time in ns of uptime */
static int64_t logger_ns(int64_t uptime_ns)
{
	return (int64_t)ring.time_base * NS_PER_S + uptime_ns;
}

/* --- flash access, never outside the ring --------------------------------- */

static bool ring_bounds_ok(uint32_t sector, uint32_t off, size_t len)
{
	bool ok = sector < ring.sectors && off + len <= DATALOG_SECTOR_SIZE;

	__ASSERT(ok, "datalog: access outside the ring (sector %u, offset %u)", sector, off);
	return ok;
}

static int ring_read(uint32_t sector, uint32_t off, void *data, size_t len)
{
	if (!ring_bounds_ok(sector, off, len)) {
		return -EINVAL;
	}
	return flash_area_read(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE + off, data, len);
}

static int ring_write(uint32_t sector, uint32_t off, const void *data, size_t len)
{
	if (!ring_bounds_ok(sector, off, len)) {
		return -EINVAL;
	}
	return flash_area_write(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE + off, data, len);
}

static int ring_erase(uint32_t sector)
{
	if (!ring_bounds_ok(sector, 0, DATALOG_SECTOR_SIZE)) {
		return -EINVAL;
	}
	return flash_area_erase(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE, DATALOG_SECTOR_SIZE);
}

/* What header a sector starts with. raw gets the first MOTION_HEADER_SIZE bytes. */
static enum sector_kind sector_head(uint32_t sector, uint8_t *raw, struct datalog_segment *seg,
				    struct motion_sector *ms)
{
	if (ring_read(sector, 0, raw, MOTION_HEADER_SIZE) != 0) {
		return SEC_NONE;
	}
	if (datalog_segment_decode(raw, seg) == 0) {
		return SEC_ENV;
	}
	if (motion_sector_decode(raw, ms) == 0 && ms->sensors != 0) {
		return SEC_MOTION;
	}
	return SEC_NONE;
}

static uint32_t kind_seq(enum sector_kind kind, const struct datalog_segment *seg,
			 const struct motion_sector *ms)
{
	return (kind == SEC_ENV) ? seg->seq : ms->seq;
}

/* --- settings ------------------------------------------------------------ */

static void cfg_encode_env(uint8_t *rec)
{
	memset(rec, 0, CFG_SLOT_SIZE);
	sys_put_le32(CFG_MAGIC, &rec[0]);
	rec[4] = CFG_VERSION;
	rec[5] = cfg.mask;
	sys_put_le16(cfg.interval_s, &rec[6]);
	rec[8] = cfg.running ? 1 : 0;
	rec[9] = cfg.bthome ? 1 : 0;
	sys_put_le32(crc32_ieee(rec, 12), &rec[12]);
}

static void cfg_encode_mimu(uint8_t *rec)
{
	memset(rec, 0, CFG_SLOT_SIZE);
	sys_put_le32(MIMU_MAGIC, &rec[0]);
	rec[4] = MIMU_VERSION;
	rec[5] = cfg.mode;
	rec[6] = cfg.sensors;
	rec[7] = cfg.odr;
	rec[8] = (cfg.range_acc & 0x0F) | (cfg.range_gyr << 4);
	sys_put_le16(cfg.delay_s, &rec[9]);
	sys_put_le32(crc32_ieee(rec, 12), &rec[12]);
}

/* Newest valid record of each kind. Returns true if there was any. */
static bool cfg_load(void)
{
	uint8_t rec[CFG_SLOT_SIZE];

	cfg_next_slot = CFG_SLOTS;
	for (uint32_t i = 0; i < CFG_SLOTS; i++) {
		if (flash_area_read(ring.fa, cfg_base + i * CFG_SLOT_SIZE, rec, sizeof(rec)) != 0) {
			cfg_next_slot = i;
			break;
		}
		uint32_t magic = sys_get_le32(&rec[0]);

		if (magic == 0xFFFFFFFF) {
			cfg_next_slot = i;
			break;
		}
		if (sys_get_le32(&rec[12]) != crc32_ieee(rec, 12)) {
			continue;
		}
		if (magic == CFG_MAGIC && rec[4] == CFG_VERSION) {
			memcpy(stored_env, rec, sizeof(rec));
			have_env = true;
		} else if (magic == MIMU_MAGIC && rec[4] == MIMU_VERSION) {
			memcpy(stored_mimu, rec, sizeof(rec));
			have_mimu = true;
		}
	}

	if (have_env) {
		cfg.mask = stored_env[5] & DATALOG_REC_ALL;
		cfg.interval_s = sys_get_le16(&stored_env[6]);
		cfg.running = stored_env[8] != 0;
		cfg.bthome = stored_env[9] != 0;
	}
	if (have_mimu) {
		cfg.mode = (stored_mimu[5] == DATALOG_MODE_MOTION) ? DATALOG_MODE_MOTION
								  : DATALOG_MODE_ENV;
		cfg.sensors = stored_mimu[6] & MOTION_SENSOR_ALL;
		cfg.odr = stored_mimu[7];
		cfg.range_acc = stored_mimu[8] & 0x0F;
		cfg.range_gyr = stored_mimu[8] >> 4;
		cfg.delay_s = sys_get_le16(&stored_mimu[9]);
	}
	/* only one mode runs */
	if (cfg.mode == DATALOG_MODE_MOTION) {
		cfg.running = false;
	}
	return have_env || have_mimu;
}

/* Persists the settings, unless flash already holds exactly these values -
 * every start/stop command would otherwise burn a slot for nothing. */
static void cfg_save(void)
{
	uint8_t env[CFG_SLOT_SIZE];
	uint8_t mimu[CFG_SLOT_SIZE];
	bool w_env, w_mimu;

	cfg_encode_env(env);
	cfg_encode_mimu(mimu);
	w_env = !have_env || memcmp(env, stored_env, sizeof(env)) != 0;
	w_mimu = !have_mimu || memcmp(mimu, stored_mimu, sizeof(mimu)) != 0;
	/* A board that never used the motion logger does not need the record:
	 * without it, it is in environment mode anyway. */
	if (!have_mimu && cfg.mode == DATALOG_MODE_ENV && cfg.sensors == 0) {
		w_mimu = false;
	}
	if (!w_env && !w_mimu) {
		return;
	}

	if (cfg_next_slot + (w_env ? 1 : 0) + (w_mimu ? 1 : 0) > CFG_SLOTS) {
		if (flash_area_erase(ring.fa, cfg_base, DATALOG_SECTOR_SIZE) != 0) {
			return;
		}
		cfg_next_slot = 0;
		/* everything that was stored has to be written again */
		w_env = true;
		w_mimu = have_mimu || w_mimu;
	}
	if (w_env) {
		if (flash_area_write(ring.fa, cfg_base + cfg_next_slot * CFG_SLOT_SIZE, env,
				     sizeof(env)) == 0) {
			memcpy(stored_env, env, sizeof(env));
			have_env = true;
		}
		cfg_next_slot++;
	}
	if (w_mimu) {
		if (flash_area_write(ring.fa, cfg_base + cfg_next_slot * CFG_SLOT_SIZE, mimu,
				     sizeof(mimu)) == 0) {
			memcpy(stored_mimu, mimu, sizeof(mimu));
			have_mimu = true;
		}
		cfg_next_slot++;
	}
}

static void state_update(void)
{
	k_spinlock_key_t key = k_spin_lock(&state_lock);

	state.running = cfg.running;
	state.mask = cfg.mask;
	state.interval_s = cfg.interval_s;
	state.bthome = cfg.bthome;
	state.mode = cfg.mode;
	state.motion_state = mot.state;
	state.end_reason = mot.end_reason;
	state.sensors = cfg.sensors;
	state.odr = cfg.odr;
	state.range_acc = cfg.range_acc;
	state.range_gyr = cfg.range_gyr;
	state.delay_s = cfg.delay_s;
	state.samples = summary.samples;
	state.recordings = summary.recordings;
	state.utc_start = summary.utc_start;
	state.duration_ms = summary.duration_ms;
	state.flags = summary.flags;
	state.period_ns = summary.period_ns;
	k_spin_unlock(&state_lock, key);
}

void datalog_get_state(struct datalog_state *out)
{
	k_spinlock_key_t key = k_spin_lock(&state_lock);

	*out = state;
	k_spin_unlock(&state_lock, key);
}

/* --- ring buffer: writing ------------------------------------------------ */

static off_t slot_off(uint32_t slot)
{
	return (off_t)slot * DATALOG_SLOT_SIZE;
}

/* The sector after the one in use, erased. */
static int sector_advance(uint32_t *sector)
{
	*sector = (uint32_t)(ring.cur_sector + 1) % ring.sectors;
	return ring_erase(*sector);
}

/*
 * Write an environment segment header for records that start at clock_s.
 *
 * It goes into the sector in use if that is an environment sector with room
 * for it and at least one record, otherwise the next sector of the ring is
 * started (seq_step = 1). A larger seq_step always starts a new sector, see
 * ring_clear().
 */
static int segment_begin(uint32_t clock_s, uint16_t interval_s, uint8_t mask, uint32_t seq_step)
{
	bool advance = seq_step > 1 || ring.cur_sector < 0 || ring.cur_kind != SEC_ENV ||
		       ring.next_slot + DATALOG_SEGMENT_SLOTS >= DATALOG_SLOTS_PER_SECTOR;
	uint32_t sector = (uint32_t)ring.cur_sector;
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
		err = sector_advance(&sector);
		if (err != 0) {
			return err;
		}
	}
	datalog_segment_encode(raw, &seg);
	err = ring_write(sector, slot_off(slot), raw, sizeof(raw));
	if (advance) {
		if (err != 0) {
			/* The sector stays erased and is tried again next time. */
			return err;
		}
		ring.cur_sector = sector;
		ring.cur_kind = SEC_ENV;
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
 * Append one environment record taken at clock_s. A segment header is put
 * in front of it unless the record is the next one on the raster of the
 * open segment.
 */
static int log_append(uint32_t clock_s, uint16_t interval_s, uint8_t mask,
		      const struct datalog_sample *sample)
{
	uint8_t record[DATALOG_SLOT_SIZE];
	int err = 0;

	(void)datalog_record_encode(record, mask, sample);

	if (!ring.seg_open || ring.cur_kind != SEC_ENV ||
	    ring.next_slot >= DATALOG_SLOTS_PER_SECTOR || ring.seg.interval_s != interval_s ||
	    ring.seg.mask != mask || ring.seg.utc_valid != utc.valid ||
	    clock_s != ring.seg.clock_s + ring.seg_count * interval_s) {
		err = segment_begin(clock_s, interval_s, mask, 1);
	}
	if (err == 0) {
		err = ring_write(ring.cur_sector, slot_off(ring.next_slot), record, sizeof(record));
		/* Used even if the write failed, see segment_begin(). A reader
		 * finds a damaged slot there and counts it as a record without
		 * values, so the times of the records behind it stay right. */
		ring.next_slot++;
		ring.seg_count++;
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

/* Reads the slots of one environment sector in order. */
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
		if (ring_read(c->sector, slot_off(c->slot), c->buf, n * DATALOG_SLOT_SIZE) != 0) {
			return NULL;
		}
		c->buf_slot = c->slot;
		c->buf_n = n;
	}
	return &c->buf[(c->slot - c->buf_slot) * DATALOG_SLOT_SIZE];
}

/* Read what the cursor points at and step over it. */
static enum item cursor_next(struct cursor *c, struct datalog_segment *seg,
			     struct datalog_sample *sample)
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

/* Index of the sector i steps after the one in use (1 = oldest candidate,
 * ring.sectors = the one in use itself), and the sequence number it must
 * have to be part of the ring: exactly what a ring written without gaps has
 * at that place. */
static uint32_t ring_index(uint32_t i, uint32_t *expected_seq)
{
	*expected_seq = ring.seq - (ring.sectors - i);
	return ((uint32_t)ring.cur_sector + i) % ring.sectors;
}

/* Ring sector i, if it is an environment sector of the ring. */
static bool ring_sector(uint32_t i, uint32_t *sector, uint16_t *end, struct datalog_segment *first)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	struct datalog_segment seg;
	struct motion_sector ms;
	uint32_t seq;

	*sector = ring_index(i, &seq);
	*end = (i == ring.sectors) ? ring.next_slot : DATALOG_SLOTS_PER_SECTOR;

	if (sector_head(*sector, raw, &seg, &ms) != SEC_ENV || seg.seq != seq) {
		return false;
	}
	if (first != NULL) {
		*first = seg;
	}
	return true;
}

/* Ring sector i, if it is a motion sector of the ring. raw: its header. */
static bool ring_motion_sector(uint32_t i, uint32_t *sector, struct motion_sector *ms,
			       uint8_t *raw)
{
	struct datalog_segment seg;
	uint32_t seq;

	*sector = ring_index(i, &seq);
	return sector_head(*sector, raw, &seg, ms) == SEC_MOTION && ms->seq == seq;
}

/* Number of samples in a motion sector. A sector without a count (power
 * lost while recording) is searched from the end for the last sample. */
static uint16_t motion_count(uint32_t sector, const struct motion_sector *ms, const uint8_t *raw)
{
	static uint8_t scan[MOTION_BUF_SIZE];
	size_t size = motion_sample_size(ms->sensors);
	uint16_t spp = motion_samples_per_sector(ms->sensors);
	uint16_t count;
	uint16_t n = spp;

	if (motion_count_decode(&raw[MOTION_COUNT_POS], &count) == 0) {
		return MIN(count, spp);
	}
	while (n > 0) {
		uint16_t chunk = MIN(n, MOTION_BUF_SIZE / size);
		uint16_t first = n - chunk;

		if (ring_read(sector, MOTION_HEADER_SIZE + first * size, scan, chunk * size) != 0) {
			return 0;
		}
		for (int j = chunk - 1; j >= 0; j--) {
			if (!motion_sample_is_erased(&scan[j * size], size)) {
				return first + j + 1;
			}
		}
		n = first;
	}
	return 0;
}

/* Find where writing stopped before the reset. */
static void ring_scan(void)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	struct datalog_segment seg = {0};
	struct motion_sector ms;
	struct datalog_sample sample;
	uint32_t count = 0;
	enum item item;
	bool have_motion = false;
	uint32_t motion_seq = 0;

	ring.cur_sector = -1;
	ring.seq = 0;

	for (uint32_t sector = 0; sector < ring.sectors; sector++) {
		enum sector_kind kind = sector_head(sector, raw, &seg, &ms);
		uint32_t seq = kind_seq(kind, &seg, &ms);

		if (kind == SEC_NONE) {
			continue;
		}
		if (ring.cur_sector < 0 || seq > ring.seq) {
			ring.cur_sector = sector;
			ring.cur_kind = kind;
			ring.seq = seq;
		}
		if (kind == SEC_MOTION && (!have_motion || seq > motion_seq)) {
			have_motion = true;
			motion_seq = seq;
			ring.last_rec = ms.rec;
		}
	}
	if (ring.cur_sector < 0) {
		/* Empty - or still the 32-byte format of 1.1.x, which has no
		 * headers: it is simply overwritten. */
		return;
	}

	(void)sector_head(ring.cur_sector, raw, &seg, &ms);
	if (ring.cur_kind == SEC_MOTION) {
		uint16_t n = motion_count(ring.cur_sector, &ms, raw);
		uint32_t utc_s;

		ring.msec = ms;
		ring.msec_utc = motion_utc_decode(&raw[MOTION_UTC_POS], &utc_s) != -ENOENT;
		/* never written into again */
		ring.next_slot = DATALOG_SLOTS_PER_SECTOR;
		ring.time_base = (uint32_t)(motion_sample_time_ns(&ms, n) / NS_PER_S) + 1;
		ring.session = ms.session + 1;
		/* no count: the recording was cut off by a reset */
		if (motion_count_decode(&raw[MOTION_COUNT_POS], &n) != 0) {
			mot.end_reason = DATALOG_END_RESET;
		}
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
}

/* --- motion summary -------------------------------------------------------- */

static int64_t sector_start_ns(const struct motion_sector *ms)
{
	return motion_sample_time_ns(ms, 0);
}

/* What the readout of the newest recording gives, for the state read. */
static void summary_update(void)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	struct motion_sector ms;
	struct motion_sector oldest = {0};
	bool found = false;
	uint16_t target = 0;
	uint16_t session = 0;
	uint16_t prev_rec = 0;
	bool have_prev = false;
	bool have_off = false;
	uint32_t off = 0;
	int64_t end_ns = 0;
	uint32_t sector;

	memset(&summary, 0, sizeof(summary));
	if (!ring.ready || ring.cur_sector < 0) {
		return;
	}

	/* newest first */
	for (uint32_t i = ring.sectors; i >= 1; i--) {
		uint32_t utc_s;

		if (!ring_motion_sector(i, &sector, &ms, raw)) {
			continue;
		}
		if (!have_prev || ms.rec != prev_rec) {
			summary.recordings++;
			have_prev = true;
			prev_rec = ms.rec;
		}
		if (!found) {
			found = true;
			target = ms.rec;
			session = ms.session;
			summary.period_ns = ms.period_ns;
			end_ns = motion_sample_time_ns(&ms, motion_count(sector, &ms, raw));
		}
		if (ms.rec == target && ms.session == session) {
			summary.samples += motion_count(sector, &ms, raw);
			oldest = ms;
			if (ms.flags & MOTION_FLAG_GAP) {
				summary.flags |= BIT(1);
			}
		}
		if (!have_off && ms.session == session &&
		    motion_utc_decode(&raw[MOTION_UTC_POS], &utc_s) == 0) {
			have_off = true;
			off = utc_s - ms.clock_s;
		}
	}
	if (!found) {
		return;
	}
	if (!(oldest.flags & MOTION_FLAG_FIRST)) {
		summary.flags |= BIT(0);
	}
	if (!have_off && session == ring.session && utc.valid) {
		have_off = true;
		off = utc.offset;
	}
	if (have_off) {
		summary.utc_start = oldest.clock_s + off;
	}
	summary.duration_ms = (uint32_t)((end_ns - sector_start_ns(&oldest)) / 1000000);
}

/* --- environment logging --------------------------------------------------- */

/* Shared between the datalog work queue (tick_start) and the system work
 * queue (tick_work_handler). */
static struct k_spinlock tick_lock;
static int64_t tick_due;
static uint16_t tick_interval;
static uint8_t tick_mask;

/* (Re)start the raster of the records: the first one is due one interval
 * from now. */
static void tick_start(void)
{
	bool on = cfg.mode == DATALOG_MODE_ENV && cfg.running && cfg.mask != 0 &&
		  cfg.interval_s != 0 && ring.fa != NULL;
	k_spinlock_key_t key = k_spin_lock(&tick_lock);

	tick_interval = on ? cfg.interval_s : 0;
	tick_mask = on ? cfg.mask : 0;
	tick_due = k_uptime_ticks() + (int64_t)cfg.interval_s * TICKS_PER_S;
	k_spin_unlock(&tick_lock, key);

	if (on) {
		k_work_reschedule(&tick_work, K_TIMEOUT_ABS_TICKS(tick_due));
	} else {
		(void)k_work_cancel_delayable(&tick_work);
	}
}

/* System work queue: the sensors are read where the live measurement reads
 * them; only the result goes to the datalog queue. */
static void tick_work_handler(struct k_work *work)
{
	struct env_msg msg = {0};
	int64_t now = k_uptime_ticks();
	k_spinlock_key_t key = k_spin_lock(&tick_lock);
	int64_t step = (int64_t)tick_interval * TICKS_PER_S;
	int64_t due = tick_due;

	ARG_UNUSED(work);

	msg.interval_s = tick_interval;
	msg.mask = tick_mask;
	if (step == 0 || msg.mask == 0) {
		k_spin_unlock(&tick_lock, key);
		return;
	}
	/* tick_start() moved the raster while this run was already queued */
	if (now + TICKS_PER_S / 100 < due) {
		k_spin_unlock(&tick_lock, key);
		k_work_reschedule(&tick_work, K_TIMEOUT_ABS_TICKS(due));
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
	k_spin_unlock(&tick_lock, key);
	k_work_reschedule(&tick_work, K_TIMEOUT_ABS_TICKS(due + step));

	/* While a phone is connected the sensors belong to the live
	 * measurement; logging pauses. */
	if (atomic_get(&connected)) {
		return;
	}

	/* A value that could not be measured stays NaN and is stored as
	 * "missing". */
	float co2 = NAN, temperature = NAN, humidity = NAN, pressure = NAN;

	if (msg.mask & DATALOG_SENSOR_CO2) {
		stcc4_read_once(&co2);
	}
	if (msg.mask & (DATALOG_SENSOR_TEMP | DATALOG_SENSOR_HUMIDITY)) {
		hdc_read_once(&temperature, &humidity);
	}
	if (msg.mask & DATALOG_SENSOR_PRESSURE) {
		bmp_read_once(&pressure, NULL);
	}

	msg.due = due;
	msg.sample.co2_ppm = co2;
	msg.sample.temperature_c = temperature;
	msg.sample.humidity_rh = humidity;
	msg.sample.pressure_hpa = pressure;
	if (k_msgq_put(&env_q, &msg, K_NO_WAIT) == 0) {
		k_work_submit_to_queue(&datalog_wq, &append_work);
	}

	/* Push the same values out over BTHome so receivers that never connect
	 * (Home Assistant and friends) see them - only those really measured. */
	uint8_t pub = 0;

	pub |= (msg.mask & DATALOG_SENSOR_CO2) && !isnan(co2) ? DATALOG_SENSOR_CO2 : 0;
	pub |= (msg.mask & DATALOG_SENSOR_TEMP) && !isnan(temperature) ? DATALOG_SENSOR_TEMP : 0;
	pub |= (msg.mask & DATALOG_SENSOR_HUMIDITY) && !isnan(humidity) ? DATALOG_SENSOR_HUMIDITY
									 : 0;
	pub |= (msg.mask & DATALOG_SENSOR_PRESSURE) && !isnan(pressure) ? DATALOG_SENSOR_PRESSURE
									 : 0;
	if (pub != 0) {
		bthome_publish(pub, isnan(co2) ? 0 : co2, isnan(temperature) ? 0 : temperature,
			       isnan(humidity) ? 0 : humidity, isnan(pressure) ? 0 : pressure);
	}
}

static void append_work_handler(struct k_work *work)
{
	struct env_msg msg;

	ARG_UNUSED(work);

	while (k_msgq_get(&env_q, &msg, K_NO_WAIT) == 0) {
		/* a reading from before the last command is not stored */
		if (!ring.ready || cfg.mode != DATALOG_MODE_ENV || !cfg.running ||
		    msg.mask != cfg.mask || msg.interval_s != cfg.interval_s) {
			continue;
		}
		(void)log_append(logger_time_at(msg.due), msg.interval_s, msg.mask, &msg.sample);
	}
}

/* --- motion logging -------------------------------------------------------- */

/* Nominal sample period: 6667 Hz / 2^n, corrected by INTERNAL_FREQ_FINE
 * (0.15 % per LSB, datasheet). Only a start value: the period is measured. */
static uint32_t period_nominal_ns(uint8_t odr, int8_t freq_fine)
{
	static const uint16_t div[] = {512, 256, 128, 64, 32};
	uint16_t d = div[CLAMP(odr, 1, 5) - 1];

	return (uint32_t)((int64_t)d * 10000LL * NS_PER_S /
			  (6667LL * (10000 + 15 * (int32_t)freq_fine)));
}

/* uptime [ns] at which FIFO sample p was taken */
static int64_t motion_time(uint32_t p)
{
	return mot.anchor_ns + ((int64_t)p - (int64_t)mot.anchor_p) * mot.period_ns;
}

/* The FIFO reached the watermark at uptime ns: sample p was just written. */
static void motion_anchor(int64_t ns, uint32_t p)
{
	if (!mot.base_valid) {
		mot.base_valid = true;
		mot.base_ns = ns;
		mot.base_p = p;
	} else if (p >= mot.base_p + MOTION_PERIOD_MIN) {
		/* over the whole recording: the error of single interrupt
		 * times does not add up */
		mot.period_ns = (uint32_t)((ns - mot.base_ns) / (int64_t)(p - mot.base_p));
		mot.period_measured = true;
	}
	mot.anchor_valid = true;
	mot.anchor_ns = ns;
	mot.anchor_p = p;
}

static int motion_write_header(void);

static void motion_flush(void)
{
	if (mot.buf_fill == 0 || !mot.sector_open) {
		mot.buf_fill = 0;
		return;
	}
	(void)ring_write(mot.sector, MOTION_HEADER_SIZE + mot.sec_written * mot.sample_size,
			 mot.buf, mot.buf_fill);
	mot.sec_written += mot.buf_fill / mot.sample_size;
	mot.buf_fill = 0;
}

static void motion_close_sector(void)
{
	uint8_t field[MOTION_COUNT_LEN];

	motion_flush();
	if (!mot.sector_open) {
		return;
	}
	/* recording ended before the period was measured: the estimate */
	if (mot.hdr_pending) {
		(void)motion_write_header();
	}
	motion_count_encode(field, mot.sec_count);
	(void)ring_write(mot.sector, MOTION_COUNT_POS, field, sizeof(field));
	mot.sector_open = false;
}

/* Header of the open sector, with the period known now: the time of its
 * first sample and the period that leads from it to the others. */
static int motion_write_header(void)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	int64_t ns = logger_ns(motion_time(mot.sec_p0));
	struct motion_sector ms = {
		.sensors = mot.sensors,
		.odr = cfg.odr,
		.range_acc = cfg.range_acc,
		.range_gyr = cfg.range_gyr,
		.seq = mot.sec_seq,
		.session = ring.session,
		.rec = mot.rec,
		.clock_s = (uint32_t)(ns / NS_PER_S),
		.clock_frac = (uint16_t)((ns % NS_PER_S) * 65536 / NS_PER_S),
		.flags = mot.sec_flags,
		.freq_fine = mot.freq_fine,
		.period_ns = mot.period_ns,
	};
	int err;

	mot.hdr_pending = false;
	motion_sector_encode(raw, &ms);
	/* the wall-clock time, if known already, goes in right away */
	if (utc.valid) {
		motion_utc_encode(&raw[MOTION_UTC_POS], ms.clock_s + utc.offset);
	}
	err = ring_write(mot.sector, 0, raw, sizeof(raw));
	if (err == 0) {
		ring.msec = ms;
		ring.msec_utc = utc.valid;
	}
	return err;
}

/* Start a new sector whose first sample is FIFO sample p. */
static int motion_open_sector(uint32_t p)
{
	uint32_t sector;
	int err;

	err = sector_advance(&sector);
	if (err != 0) {
		return err;
	}
	mot.sector = sector;
	mot.sec_p0 = p;
	mot.sec_seq = ring.seq + 1;
	mot.sec_flags = (mot.first_pending ? MOTION_FLAG_FIRST : 0) |
			(mot.gap_pending ? MOTION_FLAG_GAP : 0);

	/* The first sector of a recording starts before the period could be
	 * measured: the nominal rate is up to 8 % off (A14: 112.5 Hz at
	 * "104 Hz", 218 Hz at "208 Hz"), which made the time jump back at the
	 * end of the sector. Its samples go in first, the header follows as
	 * soon as the period is known - its bytes are still erased. */
	if (mot.period_measured) {
		err = motion_write_header();
		if (err != 0) {
			return err;
		}
	} else {
		mot.hdr_pending = true;
	}
	ring.cur_sector = sector;
	ring.cur_kind = SEC_MOTION;
	ring.seq = mot.sec_seq;
	ring.next_slot = DATALOG_SLOTS_PER_SECTOR;
	ring.seg_open = false;
	ring.session_logged = true;

	mot.sector_open = true;
	mot.sec_count = 0;
	mot.sec_written = 0;
	mot.first_pending = false;
	mot.gap_pending = false;
	return 0;
}

/* One complete sample (FIFO sample p) from the FIFO. */
static void motion_sample(uint32_t p, const uint8_t *data)
{
	if (mot.discard > 0) {
		mot.discard--;
		return;
	}
	if (mot.sector_open && mot.sec_count >= mot.spp) {
		motion_close_sector();
	}
	if (!mot.sector_open && motion_open_sector(p) != 0) {
		/* flash error: the sample is lost, the next one tries again */
		mot.gap_pending = true;
		return;
	}
	memcpy(&mot.buf[mot.buf_fill], data, mot.sample_size);
	mot.buf_fill += mot.sample_size;
	mot.sec_count++;
	if (mot.buf_fill + mot.sample_size > sizeof(mot.buf) || mot.sec_count >= mot.spp) {
		motion_flush();
	}
}

/* One FIFO word; word = cumulative index of it. */
static void motion_word(uint32_t word, const uint8_t *w)
{
	uint8_t tag = w[0] >> 3;
	/* tag counter: the words of one sample time carry the same */
	uint8_t cnt = (w[0] >> 1) & 0x03;
	uint8_t bit, off;

	if (tag == LSM_FIFO_TAG_ACC && (mot.sensors & MOTION_SENSOR_ACC)) {
		bit = MOTION_SENSOR_ACC;
		off = 0;
	} else if (tag == LSM_FIFO_TAG_GYRO && (mot.sensors & MOTION_SENSOR_GYR)) {
		bit = MOTION_SENSOR_GYR;
		/* acceleration first */
		off = (mot.sensors & MOTION_SENSOR_ACC) ? 6 : 0;
	} else {
		return;
	}
	/* a word of a new sample time while the sample is incomplete: that
	 * sample lost a word (overrun), it is dropped */
	if (mot.asm_have != 0 && cnt != mot.asm_cnt) {
		mot.asm_have = 0;
	}
	mot.asm_cnt = cnt;
	memcpy(&mot.asm_buf[off], &w[1], 6);
	mot.asm_have |= bit;
	if (mot.asm_have == mot.sensors) {
		mot.asm_have = 0;
		motion_sample(word / mot.nsens, mot.asm_buf);
	}
}

/* Read what the FIFO holds. final: until it is empty (end of recording). */
static void motion_drain(bool final)
{
	static uint8_t raw[MOTION_RAW_WORDS * LSM_FIFO_WORD_SIZE];

	for (int round = 0; round < 16; round++) {
		uint16_t level;
		bool overrun;

		if (lsm_log_fifo_status(&level, &overrun) != 0) {
			return;
		}
		if (!mot.anchor_valid && level > 0) {
			/* stopped before the first watermark interrupt: the
			 * newest word in the FIFO is about now */
			mot.anchor_ns = k_ticks_to_ns_floor64(k_uptime_ticks());
			mot.anchor_p = (mot.words + level - 1) / mot.nsens;
			mot.anchor_valid = true;
		}
		if (overrun) {
			/* Samples were lost, how many is unknown. What the FIFO
			 * holds now ends about now: a provisional time until the
			 * next watermark interrupt. The period stays. */
			motion_close_sector();
			mot.gap_pending = true;
			mot.asm_have = 0;
			mot.base_valid = false;
			if (level > 0) {
				mot.anchor_ns = k_ticks_to_ns_floor64(k_uptime_ticks());
				mot.anchor_p = (mot.words + level - 1) / mot.nsens;
				mot.anchor_valid = true;
			}
		}
		if (!final && round > 0 && level < MOTION_WATERMARK) {
			/* the next watermark interrupt brings the rest */
			break;
		}
		if (level == 0) {
			break;
		}
		while (level > 0) {
			uint16_t n = MIN(level, MOTION_RAW_WORDS);

			if (lsm_log_fifo_read(raw, n) != 0) {
				return;
			}
			for (uint16_t i = 0; i < n; i++) {
				motion_word(mot.words + i, &raw[i * LSM_FIFO_WORD_SIZE]);
			}
			mot.words += n;
			level -= n;
		}
		motion_flush();
	}
}

void datalog_lsm_irq(int64_t uptime_ticks)
{
	k_spinlock_key_t key = k_spin_lock(&irq_lock);

	irq_ticks = uptime_ticks;
	irq_fresh = true;
	k_spin_unlock(&irq_lock, key);
	k_work_submit_to_queue(&datalog_wq, &fifo_work);
}

static void fifo_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&irq_lock);
	bool fresh = irq_fresh;
	int64_t ticks = irq_ticks;

	irq_fresh = false;
	k_spin_unlock(&irq_lock, key);
	ARG_UNUSED(work);

	if (mot.state != DATALOG_MOTION_RECORDING) {
		return;
	}
	if (fresh) {
		/* Since the last readout the FIFO filled up to the watermark:
		 * the word that reached it is MOTION_WATERMARK words after the
		 * last one read. */
		motion_anchor(k_ticks_to_ns_floor64(ticks),
			      (mot.words + MOTION_WATERMARK - 1) / mot.nsens);
	} else if (!mot.anchor_valid) {
		return;
	}
	motion_drain(false);
	if (mot.hdr_pending && mot.period_measured && mot.sector_open) {
		(void)motion_write_header();
	}
}

static void motion_begin(void)
{
	uint8_t end_reason = mot.end_reason;

	memset(&mot, 0, sizeof(mot));
	mot.end_reason = end_reason;
	mot.sensors = cfg.sensors;
	mot.nsens = (uint8_t)__builtin_popcount(cfg.sensors);
	mot.sample_size = motion_sample_size(cfg.sensors);
	mot.spp = motion_samples_per_sector(cfg.sensors);
	mot.rec = ++ring.last_rec;
	mot.first_pending = true;
	mot.discard = MOTION_DISCARD;

	k_spinlock_key_t key = k_spin_lock(&irq_lock);

	irq_fresh = false;
	k_spin_unlock(&irq_lock, key);

	(void)lsm_log_start(cfg.sensors, cfg.odr, cfg.range_acc, cfg.range_gyr, MOTION_WATERMARK,
			    &mot.freq_fine);
	mot.period_ns = period_nominal_ns(cfg.odr, mot.freq_fine);
	if (cfg.sensors & MOTION_SENSOR_GYR) {
		mot.discard = MAX(MOTION_DISCARD, MOTION_GYRO_SETTLE_NS / mot.period_ns + 1);
	}
	mot.state = DATALOG_MOTION_RECORDING;
	mot.end_reason = DATALOG_END_NONE;
	k_work_reschedule_for_queue(&datalog_wq, &autostop_work, K_MINUTES(AUTOSTOP_MIN));
}

/* End a recording (if one runs) and go to new_state. */
static void motion_end(uint8_t reason, uint8_t new_state)
{
	(void)k_work_cancel_delayable(&start_work);
	if (mot.state == DATALOG_MOTION_RECORDING) {
		(void)k_work_cancel_delayable(&autostop_work);
		motion_drain(true);
		lsm_log_stop();
		motion_close_sector();
		mot.end_reason = reason;
		mot.state = new_state;
		summary_update();
	}
	mot.state = new_state;
}

static void start_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (mot.state == DATALOG_MOTION_WAITING && !atomic_get(&connected) && ring.ready &&
	    cfg.mode == DATALOG_MODE_MOTION) {
		motion_begin();
		state_update();
	}
}

static void autostop_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* the mode stays motion and the data stays */
	motion_end(DATALOG_END_AUTOSTOP, DATALOG_MOTION_IDLE);
	state_update();
}

/* --- wall-clock time ----------------------------------------------------- */

#define UTC_MS_MIN       1577836800000LL /* 2020-01-01 */
#define UTC_MS_MAX       4102444800000LL /* 2100-01-01 */
#define EVENT_LEN        17
#define EVENT_SYSTEM_POS 9

void datalog_event_received(const uint8_t *buf, size_t len)
{
	int64_t now = k_uptime_ticks();
	int64_t val;

	if (len < EVENT_LEN) {
		return;
	}
	/* big endian (phyphox); little endian accepted as well */
	val = (int64_t)sys_get_be64(&buf[EVENT_SYSTEM_POS]);
	if (val < UTC_MS_MIN || val >= UTC_MS_MAX) {
		val = (int64_t)sys_get_le64(&buf[EVENT_SYSTEM_POS]);
	}
	if (val < UTC_MS_MIN || val >= UTC_MS_MAX) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&sync_lock);

	sync_utc_ms = val;
	sync_ticks = now;
	k_spin_unlock(&sync_lock, key);
	k_work_submit_to_queue(&datalog_wq, &sync_work);
}

static void sync_work_handler(struct k_work *work)
{
	k_spinlock_key_t key = k_spin_lock(&sync_lock);
	int64_t utc_ms = sync_utc_ms;
	int64_t ticks = sync_ticks;

	k_spin_unlock(&sync_lock, key);
	ARG_UNUSED(work);

	/* Only the first time of a session is used. The uptime runs through,
	 * so it dates everything the session logs, before and after. */
	if (utc.valid || !ring.ready) {
		return;
	}
	utc.offset = (uint32_t)(utc_ms / 1000) - logger_time_at(ticks);
	utc.valid = true;

	/* Store it right away, not with the next record: there may be none
	 * before the next reset. */
	if (ring.cur_kind == SEC_ENV && ring.session_logged) {
		uint32_t next = ring.seg_open
					? ring.seg.clock_s + ring.seg_count * ring.seg.interval_s
					: logger_now();

		(void)segment_begin(next, ring.seg.interval_s, ring.seg.mask, 1);
	} else if (ring.cur_kind == SEC_MOTION && ring.msec.session == ring.session &&
		   !ring.msec_utc) {
		/* the header has room for it: written once into erased bytes */
		uint8_t field[MOTION_UTC_LEN];

		motion_utc_encode(field, ring.msec.clock_s + utc.offset);
		if (ring_write(ring.cur_sector, MOTION_UTC_POS, field, sizeof(field)) == 0) {
			ring.msec_utc = true;
		}
	}
	summary_update();
	state_update();
}

/* --- readout ------------------------------------------------------------- */

static struct k_sem dump_credits;

static void dump_packet_sent(struct bt_conn *conn, void *user_data)
{
	k_sem_give(&dump_credits);
}

/* Sends one packet, waiting for a free buffer. false: give up - the link is
 * gone, the measurement was stopped, or nothing was sent for 5 s. At most
 * DUMP_IN_FLIGHT packets are with the stack at a time, so the TX buffers
 * never run dry and nothing is lost silently. */
static bool dump_send(const uint8_t *packet, uint16_t len)
{
	for (int tries = 0; tries < 250; tries++) {
		if (k_sem_take(&dump_credits, K_SECONDS(5)) != 0) {
			return false;
		}
		int err = send_datalog_packet(packet, len, dump_packet_sent);

		if (err == 0) {
			return true;
		}
		k_sem_give(&dump_credits);
		if (err != -ENOMEM) {
			return false;
		}
		k_sleep(K_MSEC(20));
	}
	return false;
}

static struct {
	uint8_t packet[PACKET_MAX];
	uint16_t fill;
	uint16_t packet_max;
	uint16_t item_size;
	uint32_t sent;
	bool failed;
} out;

/* false: no connection to send on */
static bool out_open(uint16_t item_size)
{
	uint16_t max_len = MIN(PACKET_MAX, ble_notify_max_len());

	out.fill = 0;
	out.sent = 0;
	out.failed = false;
	out.item_size = item_size;
	/* as many whole items per packet as the connection allows */
	out.packet_max = (max_len / item_size) * item_size;
	if (out.packet_max == 0) {
		return false;
	}
	/* a previous, aborted readout may have left credits behind */
	k_sem_reset(&dump_credits);
	for (int i = 0; i < DUMP_IN_FLIGHT; i++) {
		k_sem_give(&dump_credits);
	}
	return true;
}

static bool out_flush(void)
{
	if (out.fill > 0 && !out.failed) {
		out.failed = !dump_send(out.packet, out.fill);
		out.fill = 0;
	}
	return !out.failed;
}

/* Room for the next item; false ends the readout. */
static uint8_t *out_item(void)
{
	if (out.fill + out.item_size > out.packet_max && !out_flush()) {
		return NULL;
	}
	uint8_t *p = &out.packet[out.fill];

	out.fill += out.item_size;
	out.sent++;
	return p;
}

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
	struct datalog_sample sample;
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

/*
 * Environment readout, same format as since 1.1.0: per record an int32 time
 * in s relative to the start of the phyphox measurement (negative for
 * everything logged before it), then a float32 per selected value.
 */
static void env_dump(uint16_t max_age_min)
{
	int64_t now = logger_now();
	/* 0 minutes means "everything" */
	int64_t cutoff = (max_age_min != 0) ? now - (int64_t)max_age_min * 60 : INT64_MIN;
	int64_t t0 = logger_time_at(run_start_ticks());
	bool go_on = true;

	if (cfg.mask == 0 || ring.cur_sector < 0 || !out_open(datalog_export_size(cfg.mask))) {
		return;
	}
	ahead.valid = false;

	/* oldest sector first */
	for (uint32_t i = 1; i <= ring.sectors && go_on; i++) {
		struct datalog_segment seg = {0};
		struct datalog_sample sample;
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
					int64_t t = (int64_t)seg.clock_s +
						    (int64_t)pos * seg.interval_s + shift;

					if (t >= cutoff) {
						uint8_t *p = out_item();

						if (p == NULL) {
							go_on = false;
							break;
						}
						(void)datalog_record_export(
							p, (int32_t)CLAMP(t - t0, INT32_MIN, INT32_MAX),
							cfg.mask, &sample);
					}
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
	(void)out_flush();
}

/*
 * Motion readout: recording "which" (0 = newest). Per sample float32 t in s
 * since the first sample of the recording still stored, then acceleration
 * (m/s²) and/or angular rate (°/s), x, y, z.
 */
static void motion_dump(uint16_t which)
{
	static uint8_t samples[MOTION_BUF_SIZE];
	uint8_t raw[MOTION_HEADER_SIZE];
	struct motion_sector ms;
	uint16_t target = 0;
	uint16_t prev = 0;
	bool have_prev = false;
	bool found = false;
	uint16_t ordinal = 0;
	uint8_t sensors = 0;
	int64_t t0 = 0;
	bool have_t0 = false;
	uint32_t sector;

	if (ring.cur_sector < 0) {
		return;
	}
	/* newest first, to number the recordings */
	for (uint32_t i = ring.sectors; i >= 1 && !found; i--) {
		if (!ring_motion_sector(i, &sector, &ms, raw)) {
			continue;
		}
		if (have_prev && ms.rec == prev) {
			continue;
		}
		if (have_prev) {
			ordinal++;
		}
		have_prev = true;
		prev = ms.rec;
		if (ordinal == which) {
			found = true;
			target = ms.rec;
			sensors = ms.sensors;
		}
	}
	if (!found || !out_open(motion_export_size(sensors))) {
		return;
	}

	for (uint32_t i = 1; i <= ring.sectors && !out.failed; i++) {
		if (!ring_motion_sector(i, &sector, &ms, raw) || ms.rec != target ||
		    ms.sensors != sensors) {
			continue;
		}
		size_t size = motion_sample_size(ms.sensors);
		uint16_t count = motion_count(sector, &ms, raw);

		if (!have_t0) {
			have_t0 = true;
			t0 = sector_start_ns(&ms);
		}
		for (uint16_t n = 0; n < count && !out.failed;) {
			uint16_t chunk = MIN(count - n, MOTION_BUF_SIZE / size);

			if (ring_read(sector, MOTION_HEADER_SIZE + n * size, samples, chunk * size) !=
			    0) {
				break;
			}
			for (uint16_t j = 0; j < chunk; j++) {
				uint8_t *p = out_item();

				if (p == NULL) {
					break;
				}
				float t = (float)((double)(motion_sample_time_ns(&ms, n + j) - t0) /
						  (double)NS_PER_S);

				(void)motion_sample_export(p, t, &ms, &samples[j * size]);
			}
			n += chunk;
		}
	}
	(void)out_flush();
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

	if (cfg.mode != DATALOG_MODE_ENV || cfg.mask == 0) {
		return;
	}
	/* A logger clock that has not run that long yet is put forward. */
	if (now < span) {
		ring.time_base += span - now;
		utc.offset -= span - now;
		now = span;
	}
	first = now - span;

	for (uint32_t i = 0; i < n; i++) {
		struct datalog_sample sample = {
			.co2_ppm = 400.0f + (float)(i % 600),
			.temperature_c = 20.0f + (float)(i % 50) / 10.0f,
			.humidity_rh = 40.0f + (float)(i % 30),
			.pressure_hpa = 1000.0f + (float)(i % 20) / 10.0f,
		};

		if (log_append(first + i * step, step, cfg.mask, &sample) != 0) {
			break;
		}
	}
	/* Whatever is logged next is not part of the made-up series. */
	ring.seg_open = false;
}
#endif

/* --- commands ------------------------------------------------------------ */

static bool gyro_range_ok(uint8_t code)
{
	return code == 0 || code == 1 || code == 2 || code == 4 || code == 8 || code == 12;
}

static void cmd_env_start(uint8_t mask, uint16_t interval_s)
{
	mask &= DATALOG_REC_ALL;
	interval_s = interval_s ? interval_s : DEFAULT_INTERVAL_S;
	bool clear = cfg.mode != DATALOG_MODE_ENV || mask != cfg.mask;

	if (cfg.mode == DATALOG_MODE_MOTION) {
		motion_end(DATALOG_END_STOP, DATALOG_MOTION_IDLE);
	}
	cfg.mode = DATALOG_MODE_ENV;
	cfg.mask = mask;
	cfg.interval_s = interval_s;
	cfg.running = true;
	/* another selection (or the motion data) is not continued */
	if (clear) {
		(void)ring_clear();
		summary_update();
	}
	cfg_save();
	tick_start();
}

static void cmd_motion_start(const uint8_t *b)
{
	uint8_t sensors = b[1];
	uint16_t delay_s = sys_get_le16(&b[2]);
	uint8_t odr = b[4];
	uint8_t range_acc = b[5];
	uint8_t range_gyr = b[6];

	if (sensors == 0 || (sensors & ~MOTION_SENSOR_ALL) || odr < 1 || odr > 5 ||
	    range_acc > 3 || !gyro_range_ok(range_gyr)) {
		return;
	}
	/* other settings or the environment data: the ring starts empty */
	if (cfg.mode != DATALOG_MODE_MOTION || sensors != cfg.sensors || odr != cfg.odr ||
	    range_acc != cfg.range_acc || range_gyr != cfg.range_gyr) {
		cfg.mode = DATALOG_MODE_MOTION;
		cfg.sensors = sensors;
		cfg.odr = odr;
		cfg.range_acc = range_acc;
		cfg.range_gyr = range_gyr;
		cfg.running = false;
		tick_start();
		(void)ring_clear();
		summary_update();
	}
	cfg.delay_s = delay_s;
	cfg_save();
	/* begins with the next disconnect */
	mot.state = atomic_get(&connected) ? DATALOG_MOTION_ARMED : DATALOG_MOTION_IDLE;
}

static void cmd_work_handler(struct k_work *work)
{
	struct cmd_msg cmd;

	ARG_UNUSED(work);

	while (k_msgq_get(&cmd_q, &cmd, K_NO_WAIT) == 0) {
		const uint8_t *b = cmd.b;
		uint16_t param = sys_get_le16(&b[2]);

		if (!ring.ready) {
			continue;
		}
		switch (b[0]) {
		case DATALOG_CMD_START:
			cmd_env_start(b[1], param);
			break;
		case DATALOG_CMD_STOP:
			cfg.running = false;
			motion_end(DATALOG_END_STOP, DATALOG_MOTION_IDLE);
			cfg_save();
			tick_start();
			break;
		case DATALOG_CMD_DUMP:
			/* "param" is the maximum age in minutes, 0 = everything.
			 * Only environment data: an old readout experiment must
			 * never take motion data for environment values. */
			if (cfg.mode == DATALOG_MODE_ENV) {
				env_dump(param);
			}
			atomic_set(&dump_queued, 0);
			break;
		case DATALOG_CMD_MOTION_DUMP:
			if (cfg.mode == DATALOG_MODE_MOTION) {
				motion_dump(param);
			}
			atomic_set(&dump_queued, 0);
			break;
		case DATALOG_CMD_ERASE:
			(void)ring_clear();
			summary_update();
			break;
		case DATALOG_CMD_BTHOME:
			/* "param": 0 turns the BTHome advertising bursts off */
			cfg.bthome = param != 0;
			bthome_set_enabled(cfg.bthome);
			cfg_save();
			break;
		case DATALOG_CMD_MOTION_START:
			cmd_motion_start(b);
			break;
#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
		case DATALOG_CMD_TEST_FILL:
			test_fill(param);
			break;
#endif
		default:
			break;
		}
		state_update();
	}
}

void datalog_command(const uint8_t *buf, size_t len)
{
	struct cmd_msg msg = {0};

	memcpy(msg.b, buf, MIN(len, sizeof(msg.b)));
	/* A second readout request while one is queued or running would
	 * only send everything twice. */
	bool dump = msg.b[0] == DATALOG_CMD_DUMP || msg.b[0] == DATALOG_CMD_MOTION_DUMP;

	if (dump && !atomic_cas(&dump_queued, 0, 1)) {
		return;
	}
	if (k_msgq_put(&cmd_q, &msg, K_NO_WAIT) != 0) {
		if (dump) {
			atomic_set(&dump_queued, 0);
		}
		return;
	}
	k_work_submit_to_queue(&datalog_wq, &cmd_work);
}

void datalog_configure(uint8_t cmd, uint8_t sensors_mask, uint16_t interval_s)
{
	uint8_t b[4] = {cmd, sensors_mask};

	sys_put_le16(interval_s, &b[2]);
	datalog_command(b, sizeof(b));
}

/* --- connection -------------------------------------------------------- */

void datalog_conn_changed(bool is_connected)
{
	atomic_set(&connected, is_connected);
	if (is_connected) {
		/* counted, so a short connection is not missed by the work */
		atomic_inc(&conn_seq);
	}
	k_work_submit_to_queue(&datalog_wq, &conn_work);
}

static void conn_work_handler(struct k_work *work)
{
	static atomic_val_t seen;
	atomic_val_t seq = atomic_get(&conn_seq);

	ARG_UNUSED(work);

	if (seq != seen) {
		seen = seq;
		if (mot.state == DATALOG_MOTION_RECORDING) {
			motion_end(DATALOG_END_CONNECT, DATALOG_MOTION_IDLE);
		} else if (mot.state == DATALOG_MOTION_WAITING) {
			/* nothing recorded yet: it stays armed */
			(void)k_work_cancel_delayable(&start_work);
			mot.state = DATALOG_MOTION_ARMED;
		}
	}
	if (!atomic_get(&connected) && mot.state == DATALOG_MOTION_ARMED &&
	    cfg.mode == DATALOG_MODE_MOTION) {
		mot.state = DATALOG_MOTION_WAITING;
		k_work_reschedule_for_queue(&datalog_wq, &start_work, K_SECONDS(cfg.delay_s));
	}
	state_update();
}

/* --- start-up ------------------------------------------------------------ */

static void init_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	ring_scan();
	ring.ready = true;
	summary_update();
	state_update();
	tick_start();
}

bool init_datalog(void)
{
	bool found;
	int err = flash_area_open(PM_DATALOG_ID, &ring.fa);

	k_sem_init(&dump_credits, DUMP_IN_FLIGHT, DUMP_IN_FLIGHT);
	k_work_queue_start(&datalog_wq, datalog_stack, K_THREAD_STACK_SIZEOF(datalog_stack),
			   K_PRIO_PREEMPT(10), NULL);

	if (err != 0 || ring.fa->fa_size <= DATALOG_SECTOR_SIZE) {
		ring.fa = NULL;
		return false;
	}

	/* The tail sector is the settings store, everything before it is the
	 * ring - ring_bounds_ok() keeps every access off it. */
	cfg_base = ROUND_DOWN(ring.fa->fa_size - DATALOG_SECTOR_SIZE, DATALOG_SECTOR_SIZE);
	ring.sectors = cfg_base / DATALOG_SECTOR_SIZE;

	found = cfg_load();
	/* Restored, not re-commanded: nothing here may write back to flash,
	 * otherwise every single boot would consume a config slot. */
	bthome_set_enabled(cfg.bthome);
	state_update();

	/* Scanning the ring takes a moment; do not hold up the boot. Commands
	 * that arrive meanwhile queue up behind it. */
	k_work_submit_to_queue(&datalog_wq, &init_work);
	return found;
}
