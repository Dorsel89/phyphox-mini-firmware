/*
 * Environment logging: every interval one reading of CO2, temperature,
 * humidity and pressure, appended to the ring (format 2, datalog_record.h).
 *
 * Time
 *   Records carry no time. A segment header says when the first record
 *   behind it was taken and how far apart the records are; a new header is
 *   written whenever that no longer holds (first record after a reset, other
 *   interval or selection, a pause while a phone was connected).
 *
 *   phyphox sends the wall-clock time with every event. The first one of a
 *   session is stored in a segment header and dates all records of that
 *   session, also those taken before. A readout uses it to put the sessions
 *   at their real distance. A session that never saw a phone is placed right
 *   before the session that follows it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "app/app_time.h"
#include "ble/ble.h"
#include "datalog/datalog_internal.h"

LOG_MODULE_DECLARE(datalog, CONFIG_PHYFOB_DATALOG_LOG_LEVEL);

static void tick_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_work_handler);

/* Uptime ticks at which the next record is due. */
static int64_t tick_due;

/* --- writing --------------------------------------------------------------- */

static off_t slot_offset(uint32_t slot)
{
	return (off_t)slot * DATALOG_SLOT_SIZE;
}

/*
 * Write a segment header for records that start at clock_s.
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
	err = ring_write(sector, slot_offset(slot), raw, sizeof(raw));
	if (advance) {
		if (err != 0) {
			/* The sector stays erased and is tried again next time. */
			return err;
		}
		ring.cur_sector = sector;
		ring.cur_kind = SEC_ENV;
		ring.msec_valid = false;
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

	if (!ring.seg_open || ring.cur_kind != SEC_ENV ||
	    ring.next_slot >= DATALOG_SLOTS_PER_SECTOR || ring.seg.interval_s != interval_s ||
	    ring.seg.mask != mask || ring.seg.utc_valid != utc.valid ||
	    clock_s != ring.seg.clock_s + ring.seg_count * interval_s) {
		err = segment_begin(clock_s, interval_s, mask, 1);
	}
	if (err == 0) {
		err = ring_write(ring.cur_sector, slot_offset(ring.next_slot), record,
				 sizeof(record));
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
int ring_clear(void)
{
	if (ring.cur_sector < 0) {
		return 0;
	}
	return segment_begin(logger_now(), cfg.interval_s, cfg.mask, ring.sectors + 1);
}

/* --- periodic logging ---------------------------------------------------- */

void envlog_tick_start(void)
{
	if (mcfg.mode == DATALOG_MODE_ENV && cfg.running && cfg.mask != 0 &&
	    cfg.interval_s != 0) {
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

	if (mcfg.mode != DATALOG_MODE_ENV || !cfg.running || cfg.mask == 0 || step == 0) {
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
	if (atomic_get(&datalog_connected) || ring.fa == NULL) {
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

void envlog_time_known(void)
{
	/* Store it right away, not with the next record: there may be none
	 * before the next reset. */
	if (ring.cur_kind == SEC_ENV && ring.session_logged) {
		uint32_t next = ring.seg_open
					? ring.seg.clock_s + ring.seg_count * ring.seg.interval_s
					: logger_now();

		(void)segment_begin(next, ring.seg.interval_s, ring.seg.mask, 1);
	}
}

/* --- readout ------------------------------------------------------------- */

/* Times are seconds on the logger clock of this session. */
static struct {
	uint8_t layout_mask;
	int64_t cutoff;
	int64_t t0;
} dump_ctx;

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

/* Send one record; false ends the readout. */
static bool dump_record(int64_t time_s, const struct phyfob_sample *sample)
{
	uint8_t *p;

	if (time_s < dump_ctx.cutoff) {
		return true;
	}
	/* A record is never split across two notifications. */
	p = dump_out_reserve(DATALOG_EXPORT_MAX_SIZE);
	if (p == NULL) {
		return false;
	}
	/* Seconds relative to the start of the experiment; negative for
	 * everything logged before it. */
	dump_out_commit(datalog_record_export(
		p, (int32_t)CLAMP(time_s - dump_ctx.t0, INT32_MIN, INT32_MAX),
		dump_ctx.layout_mask, sample));
	/* The link dropping or the measurement being stopped ends the readout. */
	return dump_out_go_on();
}

void envlog_dump(uint16_t max_age_min)
{
	int64_t now = logger_now();
	int64_t started = k_uptime_get();
	bool go_on = true;

	/* A readout needs a running measurement: its start is time zero of
	 * the time stamps. (v1 did not check this. phyphox only writes while
	 * a measurement runs, so the app never notices the difference; a
	 * script has to send the run control start first.) */
	if (!atomic_get(&datalog_measuring) || cfg.mask == 0 || ring.fa == NULL ||
	    ring.cur_sector < 0) {
		return;
	}
	if (!dump_out_open(DATALOG_EXPORT_MAX_SIZE)) {
		return;
	}
	dump_ctx.layout_mask = cfg.mask;
	/* 0 minutes means "everything" */
	dump_ctx.cutoff = (max_age_min != 0) ? now - (int64_t)max_age_min * 60 : INT64_MIN;
	dump_ctx.t0 = logger_time_at(app_time_get_t0());
	ahead.valid = false;

	/* oldest sector first; motion sectors are skipped by ring_sector() */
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
					go_on = dump_record((int64_t)seg.clock_s +
								    (int64_t)pos * seg.interval_s +
								    shift,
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
	(void)dump_out_flush();
	LOG_INF("readout %s: %u records in %d ms", dump_out.failed ? "aborted" : "done",
		dump_out.sent, (int)(k_uptime_get() - started));
}

#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
/* Fill the log with made-up records as if the logger had run for n
 * intervals up to now. Lets a full readout be tested within seconds. */
void envlog_test_fill(uint16_t n)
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
