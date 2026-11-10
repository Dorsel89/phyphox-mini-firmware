/**
 * @file
 * @brief Configuration check of the HDC1080 module (no hardware access).
 */

#ifndef PHYFOB_HDC1080_CFG_H_
#define PHYFOB_HDC1080_CFG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Byte positions in the configuration (cddf1006). */
#define HDC1080_CFG_ENABLE   0
#define HDC1080_CFG_INTERVAL 1

/**
 * @brief Check an HDC1080 configuration: byte 0 (enable) must be 0 or 1.
 *
 * The interval byte accepts every value (the module clamps it).
 *
 * @param cfg Complete configuration.
 * @param len Number of valid bytes in @p cfg.
 * @retval 0       Valid.
 * @retval -EINVAL Enable out of range or @p len is 0.
 */
int hdc1080_cfg_validate(const uint8_t *cfg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_HDC1080_CFG_H_ */
