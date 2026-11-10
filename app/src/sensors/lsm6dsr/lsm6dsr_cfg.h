/**
 * @file
 * @brief Configuration check of the LSM6DSR module (no hardware access).
 */

#ifndef PHYFOB_LSM6DSR_CFG_H_
#define PHYFOB_LSM6DSR_CFG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Byte positions in the configuration (cddf1002). */
#define LSM6DSR_CFG_ENABLE    0
#define LSM6DSR_CFG_RATE      1
#define LSM6DSR_CFG_RANGE_ACC 2
#define LSM6DSR_CFG_RANGE_GYR 3
#define LSM6DSR_CFG_FORMAT    4
#define LSM6DSR_CFG_SAMPLES   5
/** Number of bytes a valid configuration has (byte 6 is ignored). */
#define LSM6DSR_CFG_LEN       6

#define LSM6DSR_ENABLE_ACC 0x01
#define LSM6DSR_ENABLE_GYR 0x02

#define LSM6DSR_FORMAT_FLOAT 0
#define LSM6DSR_FORMAT_INT16 1

#define LSM6DSR_RATE_MIN 1
#define LSM6DSR_RATE_MAX 10

#define LSM6DSR_SAMPLES_MAX_FLOAT 15
#define LSM6DSR_SAMPLES_MAX_INT16 40

/**
 * @brief Check an LSM6DSR configuration.
 *
 * Needs at least 6 bytes. Enable bits 0 and 1 only, rate 1..10, accelerometer
 * range code 0..3, gyroscope range one of the codes 0, 1, 2, 4, 8, 12, format
 * 0 or 1, samples per packet 1..15 (float) or 1..40 (int16).
 *
 * @param cfg Complete configuration.
 * @param len Number of valid bytes in @p cfg.
 * @retval 0       Valid.
 * @retval -EINVAL A value is out of range or @p len is too short.
 */
int lsm6dsr_cfg_validate(const uint8_t *cfg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_LSM6DSR_CFG_H_ */
