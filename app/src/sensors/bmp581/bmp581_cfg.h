/**
 * @file
 * @brief Configuration check of the BMP581 module (no hardware access).
 */

#ifndef PHYFOB_BMP581_CFG_H_
#define PHYFOB_BMP581_CFG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Byte positions in the configuration (cddf1008). */
#define BMP581_CFG_ENABLE 0
#define BMP581_CFG_OSR    1
#define BMP581_CFG_IIR    2

/** Highest oversampling code (128x) and IIR code (coefficient 127). */
#define BMP581_OSR_MAX 7
#define BMP581_IIR_MAX 7

/**
 * @brief Check a BMP581 configuration.
 *
 * Enable must be 0 or 1; oversampling and IIR, if present, at most 7.
 *
 * @param cfg Complete configuration.
 * @param len Number of valid bytes in @p cfg.
 * @retval 0       Valid.
 * @retval -EINVAL A value is out of range or @p len is 0.
 */
int bmp581_cfg_validate(const uint8_t *cfg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_BMP581_CFG_H_ */
