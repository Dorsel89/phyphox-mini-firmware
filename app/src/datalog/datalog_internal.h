/**
 * @file
 * @brief Shared state of the datalogger files (not for other modules).
 *
 * | file          | content                                                  |
 * |---------------|----------------------------------------------------------|
 * | ring.c        | the ring in flash: access, scan, logger clock, session   |
 * | envlog.c      | environment logging and its readout (command 0x02)       |
 * | motionlog.c   | motion recording: blocks to sectors, summary, readout 0x06 |
 * | motionlog_sm.c| when a motion recording starts and ends (SMF)            |
 * | datalog.c     | start-up, settings, commands, zbus listeners             |
 *
 * Everything declared here is used on the datalog work queue only, so no
 * locking is needed. The two exceptions are marked.
 */

#ifndef PHYFOB_DATALOG_INTERNAL_H_
#define PHYFOB_DATALOG_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/storage/flash_map.h>

#include "datalog/datalog.h"
#include "datalog/datalog_record.h"
#include "datalog/motionlog_record.h"
#include "sensors/sensor_common.h"

#define TICKS_PER_S CONFIG_SYS_CLOCK_TICKS_PER_SEC
#define NS_PER_S    1000000000LL

#define PACKET_MAX 244

/* --- settings (datalog.c) ------------------------------------------------- */

/** Settings of the environment logger, as stored ("datalog/cfg"). */
struct cfg_blob {
	uint8_t mask;
	uint8_t running;
	uint8_t bthome;
	uint8_t reserved;
	uint16_t interval_s;
} __packed;

/** Settings of the motion logger, as stored ("datalog/motion"). */
struct motion_cfg_blob {
	/** DATALOG_MODE_* */
	uint8_t mode;
	/** MOTION_SENSOR_* */
	uint8_t sensors;
	uint8_t odr;
	uint8_t range_acc;
	uint8_t range_gyr;
	uint8_t reserved;
	uint16_t delay_s;
} __packed;

extern struct cfg_blob cfg;
extern struct motion_cfg_blob mcfg;

/** Persist both settings and update the copy for readers. */
void cfg_save(void);

/** Update the copy of the state that other threads read (datalog_get_state()). */
void state_update(void);

/** A link is up / a measurement runs (written by zbus listeners, any thread). */
extern atomic_t datalog_connected;
extern atomic_t datalog_measuring;

/** The datalog work queue. */
extern struct k_work_q datalog_wq;

/* --- ring (ring.c) -------------------------------------------------------- */

enum sector_kind {
	SEC_NONE,
	SEC_ENV,
	SEC_MOTION,
};

struct ring_state {
	const struct flash_area *fa;
	uint32_t sectors;
	/** Sector being written, -1 while the log is empty. */
	int32_t cur_sector;
	enum sector_kind cur_kind;
	/** Next free slot in cur_sector (environment); a motion sector counts as full. */
	uint16_t next_slot;
	/** Sequence number of cur_sector. */
	uint32_t seq;
	/** Logger clock at boot [s]. */
	uint32_t time_base;
	/** Number of this power cycle. */
	uint16_t session;
	/** A header of this session is in the ring. */
	bool session_logged;
	/** The records that follow belong to the header in "seg". */
	bool seg_open;
	/** The environment header written last. */
	struct datalog_segment seg;
	/** Slots used behind it. */
	uint32_t seg_count;
	/** Header of cur_sector if it is a motion sector; its utc field is written. */
	struct motion_sector msec;
	bool msec_valid;
	bool msec_utc;
	/** Number of the newest motion recording. */
	uint16_t last_rec;
	/** The newest motion sector was never closed: a reset cut the recording off. */
	bool motion_cut;
};

extern struct ring_state ring;

/** Wall-clock time of this session: Unix time = logger clock + offset. */
struct utc_state {
	bool valid;
	uint32_t offset;
};

extern struct utc_state utc;

/** Logger clock [s] at an uptime. */
uint32_t logger_time_at(int64_t uptime_ticks);
uint32_t logger_now(void);
/** Logger clock [ns] at an uptime in ns. */
int64_t logger_ns_at(int64_t uptime_ns);

/** Flash access within the ring; anything outside is refused (-EINVAL). */
int ring_read(uint32_t sector, uint32_t off, void *data, size_t len);
int ring_write(uint32_t sector, uint32_t off, const void *data, size_t len);
int ring_erase(uint32_t sector);

/** Which header a sector starts with. raw receives its first MOTION_HEADER_SIZE bytes. */
enum sector_kind sector_head(uint32_t sector, uint8_t *raw, struct datalog_segment *seg,
			     struct motion_sector *ms);

/**
 * @brief Physical sector of ring position i (1 = oldest candidate,
 *        ring.sectors = the one in use) and the sequence number it must have.
 */
uint32_t ring_index(uint32_t i, uint32_t *expected_seq);

/** Ring position i, if it is an environment sector of the ring. */
bool ring_sector(uint32_t i, uint32_t *sector, uint16_t *end, struct datalog_segment *first);

/** Ring position i, if it is a motion sector of the ring. raw: its header. */
bool ring_motion_sector(uint32_t i, uint32_t *sector, struct motion_sector *ms, uint8_t *raw);

/**
 * @brief Samples in a motion sector. One without a count (power lost while
 *        recording) is searched from the end for the last written sample.
 */
uint16_t motion_count(uint32_t sector, const struct motion_sector *ms, const uint8_t *raw);

/** Erase the sector after the one in use and return it (not made current). */
int sector_advance(uint32_t *sector);

/** Find where writing stopped before the reset. */
void ring_scan(void);

/* reading environment sectors slot by slot */

#define CHUNK_SLOTS 16

struct cursor {
	uint32_t sector;
	/** next slot to look at */
	uint16_t slot;
	/** slots of the sector that may hold data */
	uint16_t end;
	/** what buf holds */
	uint16_t buf_slot;
	uint16_t buf_n;
	uint8_t buf[CHUNK_SLOTS * DATALOG_SLOT_SIZE];
};

enum item {
	/** no more data in this sector */
	ITEM_END,
	ITEM_SEGMENT,
	ITEM_RECORD,
	/** a damaged slot where a record was to be */
	ITEM_GAP,
	/** a damaged segment header */
	ITEM_BROKEN,
};

/** One for walking the ring, one for looking ahead while doing so. */
extern struct cursor cur_main;
extern struct cursor cur_ahead;

void cursor_open(struct cursor *c, uint32_t sector, uint16_t slot, uint16_t end);
enum item cursor_next(struct cursor *c, struct datalog_segment *seg, struct phyfob_sample *sample);

/* --- readout (datalog.c) -------------------------------------------------- */

/** Notifications of a readout, packed with whole items. */
struct dump_out {
	uint8_t packet[PACKET_MAX];
	uint16_t fill;
	uint16_t packet_max;
	uint32_t sent;
	bool failed;
};

extern struct dump_out dump_out;

/** Start a readout. false: no connection, or it cannot carry an item of item_max bytes. */
bool dump_out_open(uint16_t item_max);
/** Room for an item of up to item_max bytes (sends the packet first if it is full); NULL ends the readout. */
uint8_t *dump_out_reserve(uint16_t item_max);
/** The item written to the reserved room is len bytes. */
void dump_out_commit(uint16_t len);
/** Send what is left. */
bool dump_out_flush(void);
/** The readout may go on: link up, measurement running, nothing failed. */
bool dump_out_go_on(void);

/* --- environment logging (envlog.c) ---------------------------------------- */

/** (Re)start the raster of the records: the first one is due one interval from now. */
void envlog_tick_start(void);
/** Forget all records (one sector erased, the sequence number jumps). */
int ring_clear(void);
/** The wall-clock time became known: store it in a header right away. */
void envlog_time_known(void);
/** Readout of the environment records (command 0x02). */
void envlog_dump(uint16_t max_age_min);
#if defined(CONFIG_PHYFOB_DATALOG_TEST_FILL)
void envlog_test_fill(uint16_t n);
#endif

/* --- motion logging (motionlog.c) ------------------------------------------ */

#if defined(CONFIG_PHYFOB_MOTIONLOG)
void motionlog_init(void);
/** Command 0x05, validated: take the settings and arm a recording. */
void motionlog_arm(const struct datalog_cmd_msg *cmd);
/** Command 0x00, or the environment logger takes over: end / disarm. */
void motionlog_stop(void);
/** Command 0x06. */
void motionlog_dump(uint16_t which);
/** Link up or down (on the datalog work queue). */
void motionlog_link(bool up);
/** The wall-clock time became known. */
void motionlog_time_known(void);
/** Recompute the summary of the newest recording (after a scan or an erase). */
void motionlog_summary_update(void);
/** Fill in the motion part of the state. */
void motionlog_get_state(struct datalog_state *st);
#else
static inline void motionlog_init(void) {}
static inline void motionlog_stop(void) {}
static inline void motionlog_link(bool up) { ARG_UNUSED(up); }
static inline void motionlog_time_known(void) {}
static inline void motionlog_summary_update(void) {}
static inline void motionlog_get_state(struct datalog_state *st) { ARG_UNUSED(st); }
#endif

#endif /* PHYFOB_DATALOG_INTERNAL_H_ */
