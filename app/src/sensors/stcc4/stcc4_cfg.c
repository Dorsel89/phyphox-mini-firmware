#include "sensors/stcc4/stcc4_cfg.h"

#include <errno.h>

int stcc4_cfg_validate(const uint8_t *cfg, size_t len)
{
	if (len < 1 || cfg[STCC4_CFG_ENABLE] > STCC4_ENABLE_CALIBRATION) {
		return -EINVAL;
	}
	if (cfg[STCC4_CFG_ENABLE] == STCC4_ENABLE_CALIBRATION &&
	    (len <= STCC4_CFG_PARAM || cfg[STCC4_CFG_PARAM] == 0)) {
		return -EINVAL;
	}
	return 0;
}
