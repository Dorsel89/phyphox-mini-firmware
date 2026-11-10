/*
 * Unit test of app/src/power/battery_curve.c: CR2032 voltage to percent.
 *
 * The expected values are computed by hand from the four linear sections of
 * battery_level_in_percent() (Nordic nRF5 SDK, app_util.h), with integer
 * division as in that function.
 */

#include <zephyr/ztest.h>

#include "power/battery_curve.h"

ZTEST(battery, test_full)
{
	zassert_equal(battery_cr2032_percent(3000), 100);
	zassert_equal(battery_cr2032_percent(3300), 100);
	zassert_equal(battery_cr2032_percent(UINT16_MAX), 100);
}

ZTEST(battery, test_section_borders)
{
	zassert_equal(battery_cr2032_percent(2900), 42);
	zassert_equal(battery_cr2032_percent(2740), 18);
	zassert_equal(battery_cr2032_percent(2440), 6);
	zassert_equal(battery_cr2032_percent(2100), 0);
}

ZTEST(battery, test_inside_sections)
{
	/* 100 - (3000 - 2950) * 58 / 100 = 100 - 29 */
	zassert_equal(battery_cr2032_percent(2950), 71);
	/* 42 - (2900 - 2820) * 24 / 160 = 42 - 12 */
	zassert_equal(battery_cr2032_percent(2820), 30);
	/* 18 - (2740 - 2590) * 12 / 300 = 18 - 6 */
	zassert_equal(battery_cr2032_percent(2590), 12);
	/* 6 - (2440 - 2270) * 6 / 340 = 6 - 3 */
	zassert_equal(battery_cr2032_percent(2270), 3);
	/* 6 - 339 * 6 / 340 = 6 - 5 (2034 / 340 = 5 in integers) */
	zassert_equal(battery_cr2032_percent(2101), 1);
	/* 100 - 1 * 58 / 100 = 100 - 0 */
	zassert_equal(battery_cr2032_percent(2999), 100);
}

ZTEST(battery, test_empty)
{
	zassert_equal(battery_cr2032_percent(2099), 0);
	zassert_equal(battery_cr2032_percent(0), 0);
}

ZTEST(battery, test_never_rises_with_falling_voltage)
{
	uint8_t last = 100;

	for (int mv = 3100; mv >= 2000; mv--) {
		uint8_t now = battery_cr2032_percent((uint16_t)mv);

		zassert_true(now <= last, "%d mV: %u %% after %u %%", mv, now, last);
		last = now;
	}
}

ZTEST_SUITE(battery, NULL, NULL, NULL, NULL, NULL);
