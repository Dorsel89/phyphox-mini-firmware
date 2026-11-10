#include "sensors/hdc1080/hdc1080_cfg.h"

#include <errno.h>

int hdc1080_cfg_validate(const uint8_t *cfg, size_t len)
{
	if (len < 1 || cfg[HDC1080_CFG_ENABLE] > 1) {
		return -EINVAL;
	}
	return 0;
}
