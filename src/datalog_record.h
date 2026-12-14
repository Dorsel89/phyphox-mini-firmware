/*
 * Byte formats of the environment datalogger (CO2, temperature, humidity,
 * pressure): what is stored in flash and what is sent to the client. Pure
 * functions without hardware access.
 *
 * Taken over from the "rework" branch (app/src/datalog/datalog_record.h,
 * format 2), adapted to this firmware.
 *
 * Flash layout: the ring is made of 4 KB sectors, each split into 409 slots
 * of 10 bytes (the last 6 bytes of a sector stay unused). A slot holds one
 * record. Records carry no time: a segment header (three slots) says when
 * the records behind it were taken.
 *
 * Record (1 slot)                   Segment header (3 slots)
 *   0  pressure  u24  0.1 Pa          0  marker   u24  0xFFFFFE
 *   3  co2       u16  ppm             3  version  u8   2
 *   5  temp      i16  0.01 degC       4  seq      u32  sequence number of the sector
 *   7  humidity  u16  0.01 %RH        8  session  u16  counts the power cycles
 *   9  crc8      u8                  10  interval u16  seconds between two records
 *                                    12  mask     u8   values that were requested
 *                                    13  flags    u8   bit 0: utc is valid
 *                                    14  clock    u32  logger clock of the next record [s]
 *                                    18  utc      u32  Unix time at "clock" [s]
 *                                    22  0xFF x4
 *                                    26  crc32    u32  over bytes 0..25
 *
 * All values little endian. A value that is not available is stored as
 * 0xFFFFFF (pressure), 0xFFFF (CO2, humidity) or 0x8000 (temperature), so a
 * record never looks like an erased slot (all 0xFF), which means "empty".
 *
 * The record at position n behind a header (n = 0, 1, ...) was taken at
 * clock + n * interval. Every sector starts with a segment header; more of
 * them follow inside a sector whenever the time or the settings change.
 */

#ifndef PHYFOB_DATALOG_RECORD_H_
#define PHYFOB_DATALOG_RECORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bits of the sensor mask, the same values as DATALOG_SENSOR_* in datalog.h
 * and as byte 1 of the datalog command on cddf1011. */
#define DATALOG_REC_CO2         0x01
#define DATALOG_REC_TEMPERATURE 0x02
#define DATALOG_REC_HUMIDITY    0x04
#define DATALOG_REC_PRESSURE    0x08
#define DATALOG_REC_ALL         0x0F

#define DATALOG_SLOT_SIZE        10
#define DATALOG_SECTOR_SIZE      4096
#define DATALOG_SLOTS_PER_SECTOR (DATALOG_SECTOR_SIZE / DATALOG_SLOT_SIZE)

/** A segment header takes this many slots. */
#define DATALOG_SEGMENT_SLOTS 3
#define DATALOG_SEGMENT_SIZE  (DATALOG_SEGMENT_SLOTS * DATALOG_SLOT_SIZE)

/** Largest record in the format sent to the client: time + four values. */
#define DATALOG_EXPORT_MAX_SIZE 20

/** One reading. NAN marks a value that is not available. */
struct datalog_sample {
	float co2_ppm;
	float temperature_c;
	float humidity_rh;
	float pressure_hpa;
};

/** What a segment header says about the records behind it. */
struct datalog_segment {
	/** Sequence number of the sector; the sector written last has the highest one. */
	uint32_t seq;
	/** Number of the power cycle the records belong to. */
	uint16_t session;
	/** Seconds between two records. */
	uint16_t interval_s;
	/** DATALOG_REC_* bits of the values that were requested. */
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
 * @brief Does this slot start a segment header? Only looks at the marker.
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
 * @param mask   DATALOG_REC_* bits of the values that were requested.
 * @param sample The values.
 * @return DATALOG_REC_* bits of the values that were really stored.
 */
uint8_t datalog_record_encode(uint8_t *out, uint8_t mask, const struct datalog_sample *sample);

/**
 * @brief Check and read a record.
 *
 * @param in     Source, DATALOG_SLOT_SIZE bytes.
 * @param sample Receives the values; those not available are NAN.
 * @retval 0        Valid record.
 * @retval -ENOENT  Empty slot (all 0xFF).
 * @retval -EILSEQ  Damaged record (e.g. power lost while writing).
 */
int datalog_record_decode(const uint8_t *in, struct datalog_sample *sample);

/**
 * @brief Build a record in the format sent to the client (unchanged since 1.0).
 *
 * int32 time followed by one float32 per bit set in @p layout_mask, in the
 * order CO2, temperature, humidity, pressure [hPa].
 *
 * @param out         Destination, DATALOG_EXPORT_MAX_SIZE bytes.
 * @param rel_time_s  Seconds relative to the start of the experiment.
 * @param layout_mask DATALOG_REC_* bits that define the layout.
 * @param sample      The values; NAN is sent for missing ones.
 * @return Number of bytes written: 4 + 4 * (bits set in layout_mask).
 */
size_t datalog_record_export(uint8_t *out, int32_t rel_time_s, uint8_t layout_mask,
			     const struct datalog_sample *sample);

/** @brief Bytes per exported record for this layout: 4 + 4 * popcount. */
size_t datalog_export_size(uint8_t layout_mask);

#endif /* PHYFOB_DATALOG_RECORD_H_ */
