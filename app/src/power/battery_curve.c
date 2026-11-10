#include "power/battery_curve.h"

#include <stddef.h>

struct curve_point {
	uint16_t millivolt;
	uint8_t percent;
};

/* Descending voltage. Source: battery_level_in_percent(), app_util.h,
 * Nordic nRF5 SDK ("linearized version of the battery's discharge curve"). */
static const struct curve_point curve[] = {
	{3000, 100}, {2900, 42}, {2740, 18}, {2440, 6}, {2100, 0},
};

uint8_t battery_cr2032_percent(uint16_t millivolt)
{
	if (millivolt >= curve[0].millivolt) {
		return curve[0].percent;
	}

	for (size_t i = 1; i < sizeof(curve) / sizeof(curve[0]); i++) {
		const struct curve_point *hi = &curve[i - 1];
		const struct curve_point *lo = &curve[i];

		if (millivolt > lo->millivolt) {
			uint32_t drop = (uint32_t)(hi->millivolt - millivolt) *
					(hi->percent - lo->percent) /
					(hi->millivolt - lo->millivolt);

			return hi->percent - (uint8_t)drop;
		}
	}
	return 0;
}
