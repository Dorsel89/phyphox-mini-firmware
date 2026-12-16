#include "sensors/bmp581/bmp581_cfg.h"

#include <errno.h>

int bmp581_cfg_validate(const uint8_t *cfg, size_t len)
{
	/* The RAM logging commands 3 and 4 of v1 are gone; the datalogger
	 * (cddf1011) replaces them. */
	if (len < 1 || cfg[BMP581_CFG_ENABLE] > 1) {
		return -EINVAL;
	}
	if ((len > BMP581_CFG_OSR && cfg[BMP581_CFG_OSR] > BMP581_OSR_MAX) ||
	    (len > BMP581_CFG_IIR && cfg[BMP581_CFG_IIR] > BMP581_IIR_MAX)) {
		return -EINVAL;
	}
	return 0;
}
