/**
 * @file
 * @brief Byte formats of the datalogger: what is stored in flash and what is
 *        sent to the client. Pure functions without hardware access.
 *
 * Flash layout (format 2): the partition is a ring of 4 KB sectors, each
 * split into 409 slots of 10 bytes (the last 6 bytes of a sector stay
 * unused). A slot holds one record. Records carry no time: a segment header
 * (three slots) says when the records behind it were taken.
 *
 * Record (1 slot)                   Segment header (3 slots)
 *   0  pressure  u24  0.1 Pa          0  marker   u24  0xFFFFFE
 *   3  co2       u16  ppm             3  version  u8   2
 *   5  temp      i16  0.01 degC       4  seq      u32  sequence number of the sector
 *   7  humidity  u16  0.01 %RH        8  session  u16  counts the resets
 *   9  crc8      u8                  10  interval u16  seconds between two records
 *                                    12  mask     u8   values that were requested
 *                                    13  flags    u8   bit 0: utc is valid
 *                                    14  clock    u32  logger clock of the next record [s]
 *                                    18  utc      u32  Unix time at "clock" [s]
 *                                    22  0xFF x4
 *                                    26  crc32    u32
 *
 * All values little endian. A value that is not available is stored as
 * 0xFFFFFF (pressure), 0xFFFF (CO2, humidity) or 0x8000 (temperature), so a
 * record never looks like an erased slot (all 0xFF), which is "empty".
 *
 * The record at position n behind a header (n = 0, 1, ...) was taken at
 * clock + n * interval. Every sector starts with a segment header; more of
 * them follow inside a sector whenever the time or the settings change.
 *
 * Earlier formats: firmware v1 used 32 byte slots (time and one float32 per
 * selected value); format 1 of this firmware used 16 byte slots with a time
 * stamp and a mask in every record.
 */

#ifndef PHYFOB_DATALOG_RECORD_H_
#define PHYFOB_DATALOG_RECORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sensors/sensor_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DATALOG_SLOT_SIZE        10
#define DATALOG_SECTOR_SIZE      4096
#define DATALOG_SLOTS_PER_SECTOR (DATALOG_SECTOR_SIZE / DATALOG_SLOT_SIZE)

/** A segment header takes this many slots. */
#define DATALOG_SEGMENT_SLOTS 3
#define DATALOG_SEGMENT_SIZE  (DATALOG_SEGMENT_SLOTS * DATALOG_SLOT_SIZE)

/** Records in a sector that holds nothing but its own header. */
#define DATALOG_RECORDS_PER_SECTOR (DATALOG_SLOTS_PER_SECTOR - DATALOG_SEGMENT_SLOTS)

/** Largest record in the format sent to the client: time + four values. */
#define DATALOG_EXPORT_MAX_SIZE 20

/** What a segment header says about the records behind it. */
struct datalog_segment {
	/** Sequence number of the sector; the sector written last has the highest one. */
	uint32_t seq;
	/** Number of the power cycle the records belong to. */
	uint16_t session;
	/** Seconds between two records. */
	uint16_t interval_s;
	/** LOG_SENSOR_* bits of the values that were requested. */
	uint8_t mask;
	/** utc_s is valid. */
	bool utc_valid;
	/** Logger clock of the first record behind the header [s]. */
	uint32_t clock_s;
	/** Unix time that belongs to clock_s [s]; 0 if not known. */
	uint32_t utc_s;
};

/**
 * @brief Build a segment header.
 * @param out Destination, DATALOG_SEGMENT_SIZE bytes.
 */
void datalog_segment_encode(uint8_t *out, const struct datalog_segment *seg);

/**
 * @brief Check and read a segment header.
 * @param in Source, DATALOG_SEGMENT_SIZE bytes.
 * @retval 0       Valid, *seg is set.
 * @retval -ENOENT Not a header (erased, a record, foreign data or damaged).
 */
int datalog_segment_decode(const uint8_t *in, struct datalog_segment *seg);

/**
 * @brief Does this slot start a segment header?
 *
 * Only looks at the marker. Whether the header is intact is for
 * datalog_segment_decode() to say.
 *
 * @param slot DATALOG_SLOT_SIZE bytes.
 */
bool datalog_slot_is_segment(const uint8_t *slot);

/**
 * @brief Build a record.
 *
 * A value that is NAN or not requested is stored as "not available", so a
 * failed sensor read never ends up as a value.
 *
 * @param out    Destination, DATALOG_SLOT_SIZE bytes.
 * @param mask   LOG_SENSOR_* bits of the values that were requested.
 * @param sample The values.
 * @return LOG_SENSOR_* bits of the values that were really stored.
 */
uint8_t datalog_record_encode(uint8_t *out, uint8_t mask, const struct phyfob_sample *sample);

/**
 * @brief Check and read a record.
 *
 * @param in     Source, DATALOG_SLOT_SIZE bytes.
 * @param sample Receives the values; those not available are NAN.
 * @retval 0        Valid record.
 * @retval -ENOENT  Empty slot.
 * @retval -EILSEQ  Damaged record (e.g. power lost while writing).
 */
int datalog_record_decode(const uint8_t *in, struct phyfob_sample *sample);

/**
 * @brief Build a record in the format sent to the client (as in v1).
 *
 * int32 time followed by one float32 per bit set in @p layout_mask, in the
 * order CO2, temperature, humidity, pressure [hPa].
 *
 * @param out         Destination, DATALOG_EXPORT_MAX_SIZE bytes.
 * @param rel_time_s  Seconds relative to the start of the experiment.
 * @param layout_mask LOG_SENSOR_* bits that define the layout.
 * @param sample      The values; NAN is sent for missing ones.
 * @return Number of bytes written: 4 + 4 * (bits set in layout_mask).
 */
size_t datalog_record_export(uint8_t *out, int32_t rel_time_s, uint8_t layout_mask,
			     const struct phyfob_sample *sample);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_DATALOG_RECORD_H_ */
