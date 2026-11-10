/**
 * @file
 * @brief Byte formats of the datalogger: what is stored in flash and what is
 *        sent to the client. Pure functions without hardware access.
 *
 * Flash layout: the partition is a ring of 4 KB sectors, each split into
 * 16 byte slots. Slot 0 of a sector is its header, the other 255 slots hold
 * one record each.
 *
 * Sector header            Record
 *   0  magic   u32           0  time      u32  seconds on the logger clock
 *   4  seq     u32           4  pressure  u32  0.1 Pa
 *   8  version u8            8  co2       u16  ppm
 *   9  0xFF x3              10  temp      i16  0.01 degC
 *  12  crc32   u32          12  humidity  u16  0.01 %RH
 *                           14  mask      u8   which values are valid
 *                           15  crc8      u8
 *
 * All values little endian. An erased slot (all 0xFF) is "empty".
 *
 * Firmware v1 used a 32 byte slot per record: the time and one float32 for
 * each selected value.
 */

#ifndef PHYFOB_DATALOG_RECORD_H_
#define PHYFOB_DATALOG_RECORD_H_

#include <stddef.h>
#include <stdint.h>

#include "sensors/sensor_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DATALOG_SLOT_SIZE        16
#define DATALOG_SECTOR_SIZE      4096
#define DATALOG_SLOTS_PER_SECTOR (DATALOG_SECTOR_SIZE / DATALOG_SLOT_SIZE)
/** Slot 0 is the sector header. */
#define DATALOG_RECORDS_PER_SECTOR (DATALOG_SLOTS_PER_SECTOR - 1)

/** Largest record in the format sent to the client: time + four values. */
#define DATALOG_EXPORT_MAX_SIZE 20

/**
 * @brief Build the header of a sector.
 * @param out Destination, DATALOG_SLOT_SIZE bytes.
 * @param seq Sequence number; the sector written last has the highest one.
 */
void datalog_header_encode(uint8_t *out, uint32_t seq);

/**
 * @brief Check and read a sector header.
 * @retval 0       Valid, *seq is set.
 * @retval -ENOENT Not a header (erased, foreign data or damaged).
 */
int datalog_header_decode(const uint8_t *in, uint32_t *seq);

/**
 * @brief Build a record.
 *
 * A value that is NAN is stored as "not available" and its bit is cleared
 * in the stored mask, so a failed sensor read never ends up as a value.
 *
 * @param out    Destination, DATALOG_SLOT_SIZE bytes.
 * @param time_s Seconds on the logger clock.
 * @param mask   LOG_SENSOR_* bits of the values that were requested.
 * @param sample The values.
 */
void datalog_record_encode(uint8_t *out, uint32_t time_s, uint8_t mask,
			   const struct phyfob_sample *sample);

/**
 * @brief Check and read a record.
 *
 * @param in     Source, DATALOG_SLOT_SIZE bytes.
 * @param time_s Receives the time.
 * @param mask   Receives the LOG_SENSOR_* bits of the valid values.
 * @param sample Receives the values; those not in the mask are NAN.
 * @retval 0        Valid record.
 * @retval -ENOENT  Empty slot.
 * @retval -EILSEQ  Damaged record (e.g. power lost while writing).
 */
int datalog_record_decode(const uint8_t *in, uint32_t *time_s, uint8_t *mask,
			  struct phyfob_sample *sample);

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
