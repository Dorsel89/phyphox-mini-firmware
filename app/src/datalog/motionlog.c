/*
 * Motion logging: acceleration and/or angular rate of the LSM6DSR at
 * 12.5-208 Hz while no phone is connected.
 *
 * Who does what
 *   motionlog_sm.c decides when a recording starts and ends. This file
 *   carries it out: it hands the sensor to the logger and back
 *   (motion_ctrl_chan), takes the blocks of samples the LSM6DSR module puts
 *   into motion_q and writes them into the ring, one recording at a time.
 *   It knows nothing about the FIFO of the sensor; a block brings the time
 *   of its first sample and the sample period.
 *
 * Sectors (format: motionlog_record.h)
 *   A motion sector has one header, then raw samples. Its header says when
 *   the first sample was taken and the period to the next ones; a new sector
 *   is a new reference point, so errors of the period do not add up. The
 *   header of a sector is written only once the period has been measured:
 *   the nominal rate is up to 8 % off (A14: 218 Hz at "208 Hz"), which made
 *   the time jump back at the end of the first sector. Its samples go in
 *   first - the header bytes stay erased until then. "count" is programmed
 *   when the sector is closed, "utc" once a phone has sent the time.
 *
 * Everything here runs on the datalog work queue.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "datalog/datalog_internal.h"
#include "datalog/motionlog_sm.h"

LOG_MODULE_DECLARE(datalog, CONFIG_PHYFOB_DATALOG_LOG_LEVEL);

/* How long the end of a recording waits for the last block of the sensor. */
#define END_GUARD K_SECONDS(5)

static void delay_work_handler(struct k_work *work);
static void autostop_work_handler(struct k_work *work);
static void end_guard_handler(struct k_work *work);
static void block_work_handler(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(delay_work, delay_work_handler);
static K_WORK_DELAYABLE_DEFINE(autostop_work, autostop_work_handler);
static K_WORK_DELAYABLE_DEFINE(end_guard, end_guard_handler);

static struct k_work_poll block_work;
static struct k_poll_event block_evt = K_POLL_EVENT_STATIC_INITIALIZER(
	K_POLL_TYPE_MSGQ_DATA_AVAILABLE, K_POLL_MODE_NOTIFY_ONLY, &motion_q, 0);

/* how the last recording ended (DATALOG_END_*) */
static uint8_t end_reason;

/* the recording being written */
static struct {
	/* between the start and the END block */
	bool active;
	uint8_t gen;
	uint8_t sensors;
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
	size_t sample_size;
	uint16_t spp;
	uint16_t rec;
	/* flags for the next sector */
	bool first_pending;
	bool gap_pending;
	/* time base from the newest block: sample p was taken at uptime
	 * t_ref_ns + (p - p_ref) * period_ns */
	bool have_time;
	int64_t t_ref_ns;
	uint32_t p_ref;
	uint32_t period_ns;
	bool measured;
	int8_t freq_fine;
	/* the next sample number expected */
	uint32_t next_p;
	/* sector being filled */
	bool sector_open;
	bool hdr_pending;
	uint32_t sector;
	uint32_t sec_seq;
	uint32_t sec_p0;
	uint8_t sec_flags;
	uint16_t sec_count;
} wr;

/* what the readout of the newest recording would give */
static struct {
	uint32_t samples;
	uint16_t recordings;
	uint32_t utc_start;
	uint32_t duration_ms;
	uint8_t flags;
	uint32_t period_ns;
} summary;

/* --- writing ----------------------------------------------------------------- */

static int64_t sample_uptime_ns(uint32_t p)
{
	return wr.t_ref_ns + ((int64_t)p - (int64_t)wr.p_ref) * wr.period_ns;
}

/* Header of the open sector, with the time base as known now. */
static int write_header(void)
{
	uint8_t raw[MOTION_HEADER_SIZE];
	struct motion_sector ms = {
		.sensors = wr.sensors,
		.odr = wr.odr,
		.range_acc = wr.range_acc,
		.range_gyr = wr.range_gyr,
		.seq = wr.sec_seq,
		.session = ring.session,
		.rec = wr.rec,
		.flags = wr.sec_flags,
		.freq_fine = wr.freq_fine,
		.period_ns = wr.period_ns,
	};
	int err;

	motion_set_clock(&ms, logger_ns_at(sample_uptime_ns(wr.sec_p0)));
	motion_sector_encode(raw, &ms);
	/* the wall-clock time, if known already, goes in right away */
	if (utc.valid) {
		motion_utc_encode(&raw[MOTION_UTC_POS], ms.clock_s + utc.offset);
	}
	wr.hdr_pending = false;
	err = ring_write(wr.sector, 0, raw, sizeof(raw));
	if (err == 0 && ring.cur_sector == (int32_t)wr.sector) {
		ring.msec = ms;
		ring.msec_valid = true;
		ring.msec_utc = utc.valid;
	}
	return err;
}

static void close_sector(void)
{
	uint8_t field[MOTION_COUNT_LEN];

	if (!wr.sector_open) {
		return;
	}
	/* recording ended before the period was measured: the estimate */
	if (wr.hdr_pending) {
		(void)write_header();
	}
	motion_count_encode(field, wr.sec_count);
	(void)ring_write(wr.sector, MOTION_COUNT_POS, field, sizeof(field));
	wr.sector_open = false;
}

/* Start a new sector whose first sample is sample p. */
static int open_sector(uint32_t p)
{
	uint32_t sector;
	int err = sector_advance(&sector);

	if (err != 0) {
		return err;
	}
	wr.sector = sector;
	wr.sec_p0 = p;
	wr.sec_seq = ring.seq + 1;
	wr.sec_flags = (wr.first_pending ? MOTION_FLAG_FIRST : 0) |
		       (wr.gap_pending ? MOTION_FLAG_GAP : 0);
	wr.sec_count = 0;
	wr.sector_open = true;
	wr.first_pending = false;
	wr.gap_pending = false;

	ring.cur_sector = sector;
	ring.cur_kind = SEC_MOTION;
	ring.seq = wr.sec_seq;
	ring.next_slot = DATALOG_SLOTS_PER_SECTOR;
	ring.seg_open = false;
	ring.session_logged = true;
	ring.msec_valid = false;

	if (wr.measured) {
		return write_header();
	}
	wr.hdr_pending = true;
	return 0;
}

/* n samples, the first one is sample p */
static void write_samples(uint32_t p, const uint8_t *data, uint16_t n)
{
	while (n > 0) {
		uint16_t k;

		if (wr.sector_open && wr.sec_count >= wr.spp) {
			close_sector();
		}
		if (!wr.sector_open && open_sector(p) != 0) {
			/* flash error: these samples are lost */
			LOG_ERR("motion: no sector to write to");
			wr.gap_pending = true;
			return;
		}
		k = MIN(n, wr.spp - wr.sec_count);
		(void)ring_write(wr.sector, MOTION_HEADER_SIZE + wr.sec_count * wr.sample_size,
				 data, k * wr.sample_size);
		wr.sec_count += k;
		p += k;
		data += k * wr.sample_size;
		n -= k;
	}
}

static void recording_ended(void)
{
	close_sector();
	wr.active = false;
	(void)k_work_cancel_delayable(&end_guard);
	LOG_INF("motion: recording %u ended (%u)", wr.rec, end_reason);
	motionlog_summary_update();
	state_update();
}

static void block_in(const struct motion_block *b)
{
	if (!wr.active || b->gen != wr.gen) {
		/* left over from an earlier recording */
		return;
	}
	if (b->n > 0) {
		wr.t_ref_ns = b->t_first_ns;
		wr.p_ref = b->first;
		wr.period_ns = b->period_ns;
		wr.measured = (b->flags & MOTION_BLOCK_MEASURED) != 0;
		wr.freq_fine = b->freq_fine;
		wr.have_time = true;

		/* samples are missing: their sector cannot be continued */
		if ((b->flags & MOTION_BLOCK_GAP) || (wr.sector_open && b->first != wr.next_p)) {
			close_sector();
			wr.gap_pending = true;
		}
		write_samples(b->first, b->data, b->n);
		wr.next_p = b->first + b->n;

		if (wr.hdr_pending && wr.measured && wr.sector_open) {
			(void)write_header();
		}
	}
	if (b->flags & MOTION_BLOCK_END) {
		recording_ended();
		/* the sensor ended it by itself */
		if (motionlog_sm_state() == DATALOG_MOTION_RECORDING) {
			motionlog_sm_event(MOTION_EVT_SENSOR_ENDED);
		}
	}
}

static void block_poll(void)
{
	block_evt.state = K_POLL_STATE_NOT_READY;
	(void)k_work_poll_submit_to_queue(&datalog_wq, &block_work, &block_evt, 1, K_FOREVER);
}

static void block_work_handler(struct k_work *work)
{
	static struct motion_block b;

	ARG_UNUSED(work);
	while (k_msgq_get(&motion_q, &b, K_NO_WAIT) == 0) {
		block_in(&b);
	}
	block_poll();
}

/* --- actions of the state machine ----------------------------------------------- */

static void publish_ctrl(bool start)
{
	struct motion_ctrl_msg msg = {
		.start = start,
		.gen = wr.gen,
		.sensors = wr.sensors,
		.odr = wr.odr,
		.range_acc = wr.range_acc,
		.range_gyr = wr.range_gyr,
	};

	(void)zbus_chan_pub(&motion_ctrl_chan, &msg, PHYFOB_PUB_TIMEOUT);
}

void motionlog_act_delay_start(void)
{
	k_work_reschedule_for_queue(&datalog_wq, &delay_work, K_SECONDS(mcfg.delay_s));
}

void motionlog_act_delay_cancel(void)
{
	(void)k_work_cancel_delayable(&delay_work);
}

void motionlog_act_record_start(void)
{
	uint8_t gen = wr.gen + 1;

	/* an earlier recording whose end never came */
	if (wr.active) {
		recording_ended();
	}
	memset(&wr, 0, sizeof(wr));
	wr.active = true;
	wr.gen = gen;
	wr.sensors = mcfg.sensors;
	wr.odr = mcfg.odr;
	wr.range_acc = mcfg.range_acc;
	wr.range_gyr = mcfg.range_gyr;
	wr.sample_size = motion_sample_size(mcfg.sensors);
	wr.spp = motion_samples_per_sector(mcfg.sensors);
	wr.rec = ++ring.last_rec;
	wr.first_pending = true;
	end_reason = DATALOG_END_NONE;

	LOG_INF("motion: recording %u starts", wr.rec);
	publish_ctrl(true);
	k_work_reschedule_for_queue(&datalog_wq, &autostop_work,
				    K_MINUTES(CONFIG_PHYFOB_MOTIONLOG_AUTOSTOP_MIN));
	state_update();
}

void motionlog_act_record_stop(uint8_t reason)
{
	(void)k_work_cancel_delayable(&autostop_work);
	end_reason = reason;
	publish_ctrl(false);
	if (wr.active) {
		/* the sensor answers with its last block */
		k_work_reschedule_for_queue(&datalog_wq, &end_guard, END_GUARD);
	}
	state_update();
}

static void delay_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	motionlog_sm_event(MOTION_EVT_DELAY_DONE);
	state_update();
}

static void autostop_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	motionlog_sm_event(MOTION_EVT_AUTOSTOP);
	state_update();
}

static void end_guard_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (wr.active) {
		LOG_WRN("motion: no end from the sensor");
		recording_ended();
	}
}

/* --- interface to datalog.c ------------------------------------------------------ */

void motionlog_init(void)
{
	end_reason = ring.motion_cut ? DATALOG_END_RESET : DATALOG_END_NONE;
	motionlog_sm_init();
	k_work_poll_init(&block_work, block_work_handler);
	block_poll();
	motionlog_summary_update();
}

void motionlog_arm(const struct datalog_cmd_msg *cmd)
{
	/* coming from the environment logger: the ring starts empty */
	if (mcfg.mode != DATALOG_MODE_MOTION) {
		mcfg.mode = DATALOG_MODE_MOTION;
		cfg.running = 0;
		envlog_tick_start();
		(void)ring_clear();
	}
	mcfg.sensors = cmd->mask & MOTION_SENSOR_ALL;
	mcfg.delay_s = cmd->param;
	mcfg.odr = cmd->odr;
	mcfg.range_acc = cmd->range_acc;
	mcfg.range_gyr = cmd->range_gyr;
	cfg_save();
	motionlog_sm_event(MOTION_EVT_ARM);
	motionlog_summary_update();
	state_update();
}

void motionlog_stop(void)
{
	motionlog_sm_event(MOTION_EVT_STOP);
	state_update();
}

void motionlog_link(bool up)
{
	motionlog_sm_event(up ? MOTION_EVT_LINK_UP : MOTION_EVT_LINK_DOWN);
	state_update();
}

void motionlog_time_known(void)
{
	/* The header of the newest sector has room for it: written once into
	 * erased bytes. Older sectors of this session get it from there. */
	if (ring.cur_kind == SEC_MOTION && ring.msec_valid && !ring.msec_utc &&
	    ring.msec.session == ring.session && !(wr.active && wr.hdr_pending)) {
		uint8_t field[MOTION_UTC_LEN];

		motion_utc_encode(field, ring.msec.clock_s + utc.offset);
		if (ring_write(ring.cur_sector, MOTION_UTC_POS, field, sizeof(field)) == 0) {
			ring.msec_utc = true;
		}
	}
	motionlog_summary_update();
	state_update();
}

void motionlog_get_state(struct datalog_state *st)
{
	st->mode = mcfg.mode;
	st->motion_state = motionlog_sm_state();
	st->end_reason = end_reason;
	st->sensors = mcfg.sensors;
	st->odr = mcfg.odr;
	st->range_acc = mcfg.range_acc;
	st->range_gyr = mcfg.range_gyr;
	st->delay_s = mcfg.delay_s;
	st->samples = summary.samples;
	st->recordings = summary.recordings;
	st->utc_start = summary.utc_start;
	st->duration_ms = summary.duration_ms;
	st->flags = summary.flags;
	st->period_ns = summary.period_ns;
	st->capacity = ring.sectors * motion_samples_per_sector(mcfg.sensors);
}

/* --- summary of the newest recording ---------------------------------------------- */

void motionlog_summary_update(void)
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
	if (ring.fa == NULL || ring.cur_sector < 0) {
		return;
	}

	/* newest first */
	for (uint32_t i = ring.sectors; i >= 1; i--) {
		uint32_t utc_s;
		uint16_t n;

		if (!ring_motion_sector(i, &sector, &ms, raw)) {
			continue;
		}
		if (!have_prev || ms.rec != prev_rec) {
			summary.recordings++;
			have_prev = true;
			prev_rec = ms.rec;
		}
		n = motion_count(sector, &ms, raw);
		if (!found) {
			found = true;
			target = ms.rec;
			session = ms.session;
			summary.period_ns = ms.period_ns;
			end_ns = motion_sample_time_ns(&ms, n);
		}
		if (ms.rec == target && ms.session == session) {
			summary.samples += n;
			oldest = ms;
			if (ms.flags & MOTION_FLAG_GAP) {
				summary.flags |= DATALOG_REC_GAPS;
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
		summary.flags |= DATALOG_REC_OVERWRITTEN;
	}
	if (!have_off && session == ring.session && utc.valid) {
		have_off = true;
		off = utc.offset;
	}
	if (have_off) {
		summary.utc_start = oldest.clock_s + off;
	}
	summary.duration_ms =
		(uint32_t)MAX((end_ns - motion_sample_time_ns(&oldest, 0)) / 1000000, 0);
}

/* --- readout ------------------------------------------------------------------- */

/*
 * Send recording "which" (0 = newest, 1 = the one before, ...): per sample
 * float32 time and the values in m/s^2 and deg/s. The time counts from the
 * first sample still stored. Relative to the start of the phyphox
 * measurement, as the environment readout does, would not work: a float32
 * at -86 400 s (a recording from yesterday) resolves only 8 ms, coarser than
 * the 5 ms between two samples at 200 Hz.
 */
void motionlog_dump(uint16_t which)
{
	static uint8_t samples[16 * MOTION_SAMPLE_MAX_SIZE];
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
	bool go_on = true;
	int64_t started = k_uptime_get();
	uint32_t sector;

	/* as the environment readout: only while a measurement runs */
	if (!atomic_get(&datalog_measuring) || ring.fa == NULL || ring.cur_sector < 0) {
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
	if (!found || !dump_out_open(motion_export_size(sensors))) {
		return;
	}

	for (uint32_t i = 1; i <= ring.sectors && go_on; i++) {
		size_t size;
		uint16_t count;

		if (!ring_motion_sector(i, &sector, &ms, raw) || ms.rec != target ||
		    ms.sensors != sensors) {
			continue;
		}
		size = motion_sample_size(ms.sensors);
		count = motion_count(sector, &ms, raw);
		if (!have_t0) {
			have_t0 = true;
			t0 = motion_sample_time_ns(&ms, 0);
		}
		for (uint16_t n = 0; n < count && go_on;) {
			uint16_t chunk = MIN(count - n, sizeof(samples) / size);

			if (ring_read(sector, MOTION_HEADER_SIZE + n * size, samples, chunk * size) !=
			    0) {
				break;
			}
			for (uint16_t j = 0; j < chunk && go_on; j++) {
				uint8_t *p = dump_out_reserve(motion_export_size(sensors));
				float t;

				if (p == NULL) {
					go_on = false;
					break;
				}
				t = (float)((double)(motion_sample_time_ns(&ms, n + j) - t0) /
					    (double)NS_PER_S);
				dump_out_commit(motion_sample_export(p, t, &ms, &samples[j * size]));
				go_on = dump_out_go_on();
			}
			n += chunk;
		}
	}
	(void)dump_out_flush();
	LOG_INF("motion readout %s: %u samples in %d ms", dump_out.failed ? "aborted" : "done",
		dump_out.sent, (int)(k_uptime_get() - started));
}
