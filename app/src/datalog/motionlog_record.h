/**
 * @file
 * @brief Byte formats of the motion datalogger (LSM6DSR acceleration and
 *        angular rate): what is stored in flash and what is sent to the
 *        client. Pure functions without hardware access.
 *
 * Same format as firmware 1.2.0 (main branch, src/motionlog_record.h).
 *
 * Flash layout: the ring is made of 4 KB sectors. A motion sector starts
 * with a 48 byte header, followed by raw samples. Samples carry no time:
 * sample n of a sector was taken at clock + n * period (see the header).
 * Headers only ever stand at the start of a sector - raw samples can hold
 * any bit pattern, so a header in the middle of a sector could not be told
 * apart from data.
 *
 * Sector header (little endian)
 *   0  marker      u32  0x554D4950 ("PIMU")
 *   4  version     u8   1
 *   5  sensors     u8   bit 0 acceleration, bit 1 angular rate
 *   6  odr         u8   rate code as byte 1 of the LSM config (cddf1002)
 *   7  ranges      u8   bits 0-3 acceleration range code, bits 4-7 angular rate range code
 *   8  seq         u32  sequence number of the sector (same sequence as the
 *                       environment format, see datalog_record.h)
 *  12  session     u16  power cycle
 *  14  rec         u16  number of the recording
 *  16  clock_s     u32  logger clock of the first sample, whole seconds
 *  20  clock_frac  u16  fraction of that second in 1/65536 s
 *  22  flags       u8   MOTION_FLAG_*
 *  23  freq_fine   i8   raw INTERNAL_FREQ_FINE of the LSM6DSR
 *  24  period_ns   u32  measured sample period
 *  28  crc32       u32  over bytes 0..27
 *  32  count       u16  samples in the sector  \  written later, when the
 *  34  crc8        u8   over bytes 32..33       /  sector is closed
 *  35  0xFF
 *  36  utc         u32  Unix time at clock_s   \  written later, once the
 *  40  crc8        u8   over bytes 36..39       /  wall-clock time is known
 *  41  0xFF x7
 *
 * count and utc stay erased (0xFF) when the header is written and are
 * programmed once later; NOR flash allows that because erased bits are 1.
 *
 * Samples: per sample 6 bytes per enabled sensor (x, y, z as int16 raw
 * values, little endian), acceleration before angular rate.
 */

#ifndef PHYFOB_MOTIONLOG_RECORD_H_
#define PHYFOB_MOTIONLOG_RECORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOTION_SECTOR_SIZE 4096
#define MOTION_HEADER_SIZE 48
#define MOTION_DATA_SIZE   (MOTION_SECTOR_SIZE - MOTION_HEADER_SIZE)

/** Sensor bits, the same as the enable bits of the LSM config (cddf1002). */
#define MOTION_SENSOR_ACC 0x01
#define MOTION_SENSOR_GYR 0x02
#define MOTION_SENSOR_ALL 0x03

/** First sector of a recording. */
#define MOTION_FLAG_FIRST 0x01
/** Samples were lost right before this sector (FIFO overrun). */
#define MOTION_FLAG_GAP   0x02

/** Offsets and sizes of the fields that are programmed later. */
#define MOTION_COUNT_POS 32
#define MOTION_COUNT_LEN 3
#define MOTION_UTC_POS   36
#define MOTION_UTC_LEN   5

/** Bytes of the largest sample: both sensors. */
#define MOTION_SAMPLE_MAX_SIZE 12

/** Largest sample in the export format: time + 6 floats. */
#define MOTION_EXPORT_MAX_SIZE 28

/** Rate codes the motion logger accepts (12.5 Hz .. 208 Hz). */
#define MOTION_ODR_MIN 1
#define MOTION_ODR_MAX 5

/** The fixed part of a sector header. */
struct motion_sector {
	/** MOTION_SENSOR_* */
	uint8_t sensors;
	/** LSM rate code */
	uint8_t odr;
	/** LSM acceleration range code (0..3) */
	uint8_t range_acc;
	/** LSM angular rate range code (0, 1, 2, 4, 8, 12) */
	uint8_t range_gyr;
	uint32_t seq;
	uint16_t session;
	uint16_t rec;
	uint32_t clock_s;
	uint16_t clock_frac;
	/** MOTION_FLAG_* */
	uint8_t flags;
	int8_t freq_fine;
	uint32_t period_ns;
};

/**
 * @brief Build a sector header. count and utc are left erased (0xFF).
 * @param out Destination, MOTION_HEADER_SIZE bytes.
 */
void motion_sector_encode(uint8_t *out, const struct motion_sector *sec);

/**
 * @brief Check and read the fixed part of a sector header.
 * @param in Source, at least the first 32 bytes of the header.
 * @retval 0       Valid, *sec is set.
 * @retval -ENOENT Not a motion header (marker, version or CRC wrong).
 */
int motion_sector_decode(const uint8_t *in, struct motion_sector *sec);

/** @brief Does this sector start with the motion marker? Only looks at bytes 0..3. */
bool motion_is_sector(const uint8_t *in);

/**
 * @brief Build the count field.
 * @param out Destination, MOTION_COUNT_LEN bytes (u16 + crc8), written to
 *            the header at MOTION_COUNT_POS.
 */
void motion_count_encode(uint8_t *out, uint16_t count);

/**
 * @brief Read the count field.
 * @param in MOTION_COUNT_LEN bytes from MOTION_COUNT_POS.
 * @retval 0       Valid.
 * @retval -ENOENT Still erased (sector not closed).
 * @retval -EILSEQ Damaged (power lost while it was written).
 */
int motion_count_decode(const uint8_t *in, uint16_t *count);

/** @brief Build the utc field (MOTION_UTC_LEN bytes: u32 + crc8). */
void motion_utc_encode(uint8_t *out, uint32_t utc_s);

/**
 * @brief Read the utc field.
 * @retval 0       Valid.
 * @retval -ENOENT Still erased (time not known when it could have been written).
 * @retval -EILSEQ Damaged.
 */
int motion_utc_decode(const uint8_t *in, uint32_t *utc_s);

/** @brief Bytes per sample: 6 per sensor bit set in @p sensors (0, 6 or 12). */
size_t motion_sample_size(uint8_t sensors);

/** @brief Samples that fit behind the header of one sector (0 if sensors is 0). */
uint16_t motion_samples_per_sector(uint8_t sensors);

/** @brief Is this sample still erased (every byte 0xFF)? */
bool motion_sample_is_erased(const uint8_t *sample, size_t len);

/**
 * @brief Time of sample n on the logger clock, in nanoseconds.
 *
 * clock_s * 1e9 + clock_frac * 1e9 / 65536 + n * period_ns.
 */
int64_t motion_sample_time_ns(const struct motion_sector *sec, uint32_t n);

/**
 * @brief Split a logger clock time in ns into clock_s and clock_frac.
 * @param ns    Logger clock [ns], not negative.
 * @param sec   Receives clock_s and clock_frac.
 */
void motion_set_clock(struct motion_sector *sec, int64_t ns);

/**
 * @brief Acceleration in m/s^2 for a raw value and an LSM range code.
 *
 * 0 = 2 g, 2 = 4 g, 3 = 8 g, 1 = 16 g; sensitivity 0.061/0.122/0.244/0.488
 * mg per LSB, 1 g = 9.81 m/s^2. Unknown code: NAN.
 */
float motion_acc_si(int16_t raw, uint8_t range_code);

/**
 * @brief Angular rate in deg/s for a raw value and an LSM range code.
 *
 * 2 = 125, 0 = 250, 4 = 500, 8 = 1000, 0x0C = 2000, 1 = 4000 deg/s;
 * sensitivity 4.375/8.75/17.5/35/70/140 mdps per LSB. Unknown code: NAN.
 */
float motion_gyr_si(int16_t raw, uint8_t range_code);

/** @brief Is this a valid acceleration range code? */
bool motion_acc_range_ok(uint8_t code);

/** @brief Is this a valid angular rate range code? */
bool motion_gyr_range_ok(uint8_t code);

/**
 * @brief Build one sample in the format sent to the client.
 *
 * float32 time [s], then for each enabled sensor three float32 (x, y, z):
 * acceleration in m/s^2 first, then angular rate in deg/s. Little endian.
 *
 * @param out   Destination, MOTION_EXPORT_MAX_SIZE bytes.
 * @param t_s   Time of the sample [s].
 * @param sec   Header of the sector the sample comes from (sensors, ranges).
 * @param raw   The stored sample, motion_sample_size(sec->sensors) bytes.
 * @return Bytes written: 4 + 12 per enabled sensor.
 */
size_t motion_sample_export(uint8_t *out, float t_s, const struct motion_sector *sec,
			    const uint8_t *raw);

/** @brief Bytes per exported sample: 4 + 12 per sensor bit set. */
size_t motion_export_size(uint8_t sensors);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_MOTIONLOG_RECORD_H_ */
