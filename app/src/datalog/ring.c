/*
 * The ring buffer of the datalogger in the external flash.
 *
 * The partition is used sector by sector. Before a sector is written it is
 * erased and gets a header with a sequence number one higher than that of
 * the sector before. After a reset the sector with the highest sequence
 * number is the one in use - nothing has to be remembered anywhere else,
 * and the log survives resets and firmware updates. When the ring is full,
 * the oldest sector is the next one to be erased.
 *
 * Two kinds of sector share the ring and its sequence numbers:
 *  - environment sectors (datalog_record.h): segment headers and 10-byte
 *    records, a header may also stand in the middle of a sector;
 *  - motion sectors (motionlog_record.h): one header, then raw samples.
 *
 * The logger clock runs with the uptime and, after a reset, carries on where
 * the last stored value left off. It is exact within one power cycle
 * ("session"); how long the device was without power it cannot know.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "datalog/datalog_internal.h"

LOG_MODULE_DECLARE(datalog, CONFIG_PHYFOB_DATALOG_LOG_LEVEL);

struct ring_state ring = {.cur_sector = -1};
struct utc_state utc;

struct cursor cur_main;
struct cursor cur_ahead;

/* --- logger clock -------------------------------------------------------- */

uint32_t logger_time_at(int64_t uptime_ticks)
{
	return ring.time_base + (uint32_t)(uptime_ticks / TICKS_PER_S);
}

uint32_t logger_now(void)
{
	return logger_time_at(k_uptime_ticks());
}

int64_t logger_ns_at(int64_t uptime_ns)
{
	return (int64_t)ring.time_base * NS_PER_S + uptime_ns;
}

/* --- flash access, never outside the ring ---------------------------------- */

static bool bounds_ok(uint32_t sector, uint32_t off, size_t len)
{
	bool ok = ring.fa != NULL && sector < ring.sectors && off + len <= DATALOG_SECTOR_SIZE;

	__ASSERT(ok, "datalog: access outside the ring (sector %u, offset %u)", sector, off);
	return ok;
}

int ring_read(uint32_t sector, uint32_t off, void *data, size_t len)
{
	if (!bounds_ok(sector, off, len)) {
		return -EINVAL;
	}
	return flash_area_read(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE + off, data, len);
}

int ring_write(uint32_t sector, uint32_t off, const void *data, size_t len)
{
	if (!bounds_ok(sector, off, len)) {
		return -EINVAL;
	}
	return flash_area_write(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE + off, data, len);
}

int ring_erase(uint32_t sector)
{
	if (!bounds_ok(sector, 0, DATALOG_SECTOR_SIZE)) {
		return -EINVAL;
	}
	return flash_area_erase(ring.fa, (off_t)sector * DATALOG_SECTOR_SIZE, DATALOG_SECTOR_SIZE);
}

int sector_advance(uint32_t *sector)
{
	*sector = (uint32_t)(ring.cur_sector + 1) % ring.sectors;
	return ring_erase(*sector);
}

/* --- headers --------------------------------------------------------------- */

enum sector_kind sector_head(uint32_t sector, uint8_t *raw, struct datalog_segment *seg,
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

uint32_t ring_index(uint32_t i, uint32_t *expected_seq)
{
	*expected_seq = ring.seq - (ring.sectors - i);
	return ((uint32_t)ring.cur_sector + i) % ring.sectors;
}

/*
 * A sector belongs to the ring only if its sequence number is exactly what
 * a ring written without gaps has at that place. Sectors of earlier runs
 * (or from before an erase, see ring_clear()) are not read.
 */
bool ring_sector(uint32_t i, uint32_t *sector, uint16_t *end, struct datalog_segment *first)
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

bool ring_motion_sector(uint32_t i, uint32_t *sector, struct motion_sector *ms, uint8_t *raw)
{
	struct datalog_segment seg;
	uint32_t seq;

	*sector = ring_index(i, &seq);
	return sector_head(*sector, raw, &seg, ms) == SEC_MOTION && ms->seq == seq;
}

uint16_t motion_count(uint32_t sector, const struct motion_sector *ms, const uint8_t *raw)
{
	static uint8_t scan[16 * MOTION_SAMPLE_MAX_SIZE];
	size_t size = motion_sample_size(ms->sensors);
	uint16_t spp = motion_samples_per_sector(ms->sensors);
	uint16_t count;
	uint16_t n = spp;

	if (motion_count_decode(&raw[MOTION_COUNT_POS], &count) == 0) {
		return MIN(count, spp);
	}
	/* Samples are written in order: the last one that is not erased ends
	 * the data. That a real sample reads all 0xFF (every axis exactly -1)
	 * is negligibly unlikely. */
	while (n > 0) {
		uint16_t chunk = MIN(n, sizeof(scan) / size);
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

/* --- reading environment sectors ------------------------------------------ */

static off_t slot_offset(uint32_t slot)
{
	return (off_t)slot * DATALOG_SLOT_SIZE;
}

void cursor_open(struct cursor *c, uint32_t sector, uint16_t slot, uint16_t end)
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
		if (ring_read(c->sector, slot_offset(c->slot), c->buf, n * DATALOG_SLOT_SIZE) != 0) {
			return NULL;
		}
		c->buf_slot = c->slot;
		c->buf_n = n;
	}
	return &c->buf[(c->slot - c->buf_slot) * DATALOG_SLOT_SIZE];
}

enum item cursor_next(struct cursor *c, struct datalog_segment *seg, struct phyfob_sample *sample)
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

/* --- scan after a reset ------------------------------------------------------ */

static void scan_env_tail(void)
{
	struct datalog_segment seg = {0};
	struct phyfob_sample sample;
	uint32_t count = 0;
	enum item item;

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

static void scan_motion_tail(const struct motion_sector *ms, const uint8_t *raw)
{
	uint16_t n = motion_count(ring.cur_sector, ms, raw);
	uint16_t count;
	uint32_t utc_s;

	ring.msec = *ms;
	ring.msec_valid = true;
	ring.msec_utc = motion_utc_decode(&raw[MOTION_UTC_POS], &utc_s) != -ENOENT;
	/* a motion sector is never written into again */
	ring.next_slot = DATALOG_SLOTS_PER_SECTOR;
	/* one second after the last sample: the clock never runs back */
	ring.time_base = (uint32_t)(motion_sample_time_ns(ms, n) / NS_PER_S) + 1;
	ring.session = ms->session + 1;
	/* no count: the recording was cut off by a reset */
	ring.motion_cut = motion_count_decode(&raw[MOTION_COUNT_POS], &count) != 0;
}

void ring_scan(void)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	struct datalog_segment seg;
	struct motion_sector ms;
	bool have_motion = false;
	uint32_t motion_seq = 0;

	ring.cur_sector = -1;
	ring.seq = 0;
	ring.msec_valid = false;

	for (uint32_t sector = 0; sector < ring.sectors; sector++) {
		enum sector_kind kind = sector_head(sector, raw, &seg, &ms);
		uint32_t seq;

		if (kind == SEC_NONE) {
			continue;
		}
		seq = (kind == SEC_ENV) ? seg.seq : ms.seq;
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
		LOG_INF("log is empty");
		return;
	}

	if (sector_head(ring.cur_sector, raw, &seg, &ms) == SEC_MOTION) {
		scan_motion_tail(&ms, raw);
	} else {
		scan_env_tail();
	}
	LOG_INF("resuming after sector %d (%s), seq %u, session %u, clock %u s", ring.cur_sector,
		ring.cur_kind == SEC_MOTION ? "motion" : "environment", ring.seq, ring.session,
		ring.time_base);
}
