#include "sensors/lsm6dsr/lsm6dsr_cfg.h"

#include <errno.h>

/* Chip codes, plain numbers so that this file needs no ST register library.
 * They mirror enum lsm6dsr_fs_xl_t (2g = 0, 16g = 1, 4g = 2, 8g = 3) and
 * enum lsm6dsr_fs_g_t of lsm6dsr_reg.h (250dps = 0, 4000dps = 1,
 * 125dps = 2, 500dps = 4, 1000dps = 8, 2000dps = 12). */
#define XL_RANGE_MAX_CODE 3 /* LSM6DSR_8g */

int lsm6dsr_cfg_validate(const uint8_t *cfg, size_t len)
{
	if (len < LSM6DSR_CFG_LEN ||
	    cfg[LSM6DSR_CFG_ENABLE] > (LSM6DSR_ENABLE_ACC | LSM6DSR_ENABLE_GYR)) {
		return -EINVAL;
	}
	if (cfg[LSM6DSR_CFG_RATE] < LSM6DSR_RATE_MIN || cfg[LSM6DSR_CFG_RATE] > LSM6DSR_RATE_MAX) {
		return -EINVAL;
	}
	if (cfg[LSM6DSR_CFG_RANGE_ACC] > XL_RANGE_MAX_CODE) {
		return -EINVAL;
	}
	switch (cfg[LSM6DSR_CFG_RANGE_GYR]) {
	case 2:  /* LSM6DSR_125dps */
	case 0:  /* LSM6DSR_250dps */
	case 4:  /* LSM6DSR_500dps */
	case 8:  /* LSM6DSR_1000dps */
	case 12: /* LSM6DSR_2000dps */
	case 1:  /* LSM6DSR_4000dps */
		break;
	default:
		return -EINVAL;
	}
	if (cfg[LSM6DSR_CFG_FORMAT] > LSM6DSR_FORMAT_INT16) {
		return -EINVAL;
	}
	/* v1 did not check this and wrote past its packet buffer. */
	if (cfg[LSM6DSR_CFG_SAMPLES] < 1 ||
	    cfg[LSM6DSR_CFG_SAMPLES] > (cfg[LSM6DSR_CFG_FORMAT] == LSM6DSR_FORMAT_FLOAT
						? LSM6DSR_SAMPLES_MAX_FLOAT
						: LSM6DSR_SAMPLES_MAX_INT16)) {
		return -EINVAL;
	}
	return 0;
}
