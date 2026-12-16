/**
 * @file
 * @brief Configuration check of the STCC4 module (no hardware access).
 */

#ifndef PHYFOB_STCC4_CFG_H_
#define PHYFOB_STCC4_CFG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Byte positions in the configuration (cddf100c). */
#define STCC4_CFG_ENABLE 0
#define STCC4_CFG_PARAM  1

/** Values of the enable byte. */
#define STCC4_ENABLE_OFF         0
#define STCC4_ENABLE_ON          1
#define STCC4_ENABLE_CALIBRATION 2

/**
 * @brief Check an STCC4 configuration.
 *
 * Enable must be 0, 1 or 2. Forced calibration (2) needs a reference value
 * in byte 1 that is not 0.
 *
 * @param cfg Complete configuration.
 * @param len Number of valid bytes in @p cfg.
 * @retval 0       Valid.
 * @retval -EINVAL A value is out of range or @p len is 0.
 */
int stcc4_cfg_validate(const uint8_t *cfg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_STCC4_CFG_H_ */
