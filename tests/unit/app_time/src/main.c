/*
 * Unit test of app/src/app/app_time.c: conversion of ticks into seconds
 * since time zero, the storage of time zero, and the wall-clock time taken
 * from a phyphox event.
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "app/app_time.h"

#define TPS 32768U /* ticks per second of the nRF52 RTC based kernel clock */

ZTEST(app_time, test_zero)
{
	zassert_equal(app_time_ticks_to_s(0, 0, TPS), 0.0f);
	zassert_equal(app_time_ticks_to_s(123456, 123456, TPS), 0.0f);
}

ZTEST(app_time, test_whole_seconds)
{
	/* 5 s after t0 = 100 ticks */
	zassert_equal(app_time_ticks_to_s(100 + 5 * (int64_t)TPS, 100, TPS), 5.0f);
	zassert_equal(app_time_ticks_to_s(TPS, 0, TPS), 1.0f);
}

ZTEST(app_time, test_fraction)
{
	/* all of these are exact in float: multiples of 2^-15 */
	zassert_equal(app_time_ticks_to_s(TPS / 2, 0, TPS), 0.5f);
	zassert_equal(app_time_ticks_to_s(TPS + TPS / 4, 0, TPS), 1.25f);
	zassert_equal(app_time_ticks_to_s(1, 0, TPS), 1.0f / 32768.0f);
	zassert_within(app_time_ticks_to_s(3, 0, 100), 0.03f, 1e-6f);
	zassert_equal(app_time_ticks_to_s(250, 0, 100), 2.5f);
}

ZTEST(app_time, test_negative_delta)
{
	/* moments before t0: whole and fraction both negative */
	zassert_equal(app_time_ticks_to_s(0, TPS / 2, TPS), -0.5f);
	zassert_equal(app_time_ticks_to_s(0, 3 * (int64_t)TPS, TPS), -3.0f);
	zassert_equal(app_time_ticks_to_s(0, 3 * (int64_t)TPS / 2, TPS), -1.5f);
}

ZTEST(app_time, test_one_day)
{
	const int64_t day = 86400LL * TPS; /* 2.8e9 ticks, does not fit int32 */

	/* 86400.5 is exact in float; tolerance covers a coarser input. */
	zassert_within(app_time_ticks_to_s(day + TPS / 2, 0, TPS), 86400.5f, 0.01f);
	zassert_within(app_time_ticks_to_s(day + 1, 0, TPS), 86400.0f, 0.01f);
	zassert_within(app_time_ticks_to_s(5 * day, day, TPS), 4 * 86400.0f, 0.1f);
}

ZTEST(app_time, test_t0_round_trip)
{
	const int64_t big = 0x123456789ALL; /* needs more than 32 bit */

	app_time_set_t0(big);
	zassert_equal(app_time_get_t0(), big);
	app_time_set_t0(-5);
	zassert_equal(app_time_get_t0(), -5);
	app_time_set_t0(0);
	zassert_equal(app_time_get_t0(), 0);
}

ZTEST(app_time, test_from_ticks_uses_t0)
{
	app_time_set_t0(1000);
	zassert_equal(app_time_from_ticks(1000), 0.0f);
	zassert_equal(app_time_from_ticks(1000 + CONFIG_SYS_CLOCK_TICKS_PER_SEC), 1.0f);
	app_time_set_t0(0);
}

/* --- wall-clock time out of a phyphox event ------------------------------- */

/* 2026-11-11T12:00:00Z in Unix milliseconds: 0x000001A1CA7AAE00 */
#define T_2026 1794398400000LL

/* Event: type (1) | experiment time int64 ms (8) | system time int64 ms (8) */
static void make_event(uint8_t *ev, int64_t sys_ms, bool big_endian)
{
	memset(ev, 0x00, 17);
	if (big_endian) {
		sys_put_be64((uint64_t)sys_ms, &ev[9]);
	} else {
		sys_put_le64((uint64_t)sys_ms, &ev[9]);
	}
}

ZTEST(app_time, test_event_big_endian)
{
	uint8_t ev[17];
	int64_t utc = 0;

	make_event(ev, T_2026, true);
	zassert_equal(ev[9], 0x00);
	zassert_equal(ev[10], 0x00);
	zassert_equal(ev[11], 0x01);
	zassert_equal(ev[12], 0xA1);
	zassert_equal(ev[13], 0xCA);
	zassert_equal(ev[14], 0x7A);
	zassert_equal(ev[15], 0xAE);
	zassert_equal(ev[16], 0x00);
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, T_2026);
}

ZTEST(app_time, test_event_little_endian_fallback)
{
	uint8_t ev[17];
	int64_t utc = 0;

	make_event(ev, T_2026, false);
	zassert_equal(ev[9], 0x00);
	zassert_equal(ev[10], 0xAE);
	zassert_equal(ev[14], 0x01);
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, T_2026);
}

ZTEST(app_time, test_event_length)
{
	uint8_t ev[24];
	int64_t utc = 0;

	make_event(ev, T_2026, true);
	memset(&ev[17], 0xAB, sizeof(ev) - 17);

	zassert_false(app_time_utc_from_event(ev, 16, &utc));
	zassert_false(app_time_utc_from_event(ev, 1, &utc));
	zassert_false(app_time_utc_from_event(ev, 0, &utc));
	zassert_equal(utc, 0);

	zassert_true(app_time_utc_from_event(ev, 17, &utc));
	zassert_equal(utc, T_2026);
	utc = 0;
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc), "longer than 17 bytes");
	zassert_equal(utc, T_2026);
}

ZTEST(app_time, test_event_implausible_time)
{
	uint8_t ev[17];
	int64_t utc = 1234;

	/* time 0 */
	make_event(ev, 0, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));

	/* 2019-12-31 and 2101-01-01, both byte orders */
	make_event(ev, 1577750400000LL, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	make_event(ev, 1577750400000LL, false);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	make_event(ev, 4133980800000LL, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	make_event(ev, 4133980800000LL, false);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, 1234);

	/* limits: 2020-01-01 is the first accepted ms, 2100-01-01 is already out */
	make_event(ev, 1577836799999LL, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	make_event(ev, 1577836800000LL, true);
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, 1577836800000LL);
	make_event(ev, 4102444799999LL, true);
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, 4102444799999LL);
	utc = 1234;
	make_event(ev, 4102444800000LL, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, 1234);

	/* all 0xFF (-1) */
	memset(ev, 0xFF, sizeof(ev));
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
}

ZTEST(app_time, test_event_other_bytes_do_not_matter)
{
	uint8_t ev[17];
	int64_t utc = 0;

	make_event(ev, T_2026, true);
	ev[0] = 0x02; /* event type */
	sys_put_be64(0x0123456789ABCDEFULL, &ev[1]); /* experiment time */
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, T_2026);

	ev[0] = 0xFF;
	memset(&ev[1], 0xFF, 8);
	utc = 0;
	zassert_true(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, T_2026);
}

ZTEST(app_time, test_event_result_untouched_on_failure)
{
	uint8_t ev[17];
	int64_t utc = 0x5A5A5A5A5A5ALL;

	make_event(ev, 0, true);
	zassert_false(app_time_utc_from_event(ev, sizeof(ev), &utc));
	zassert_equal(utc, 0x5A5A5A5A5A5ALL);

	make_event(ev, T_2026, true);
	zassert_false(app_time_utc_from_event(ev, 16, &utc));
	zassert_equal(utc, 0x5A5A5A5A5A5ALL);
}

ZTEST_SUITE(app_time, NULL, NULL, NULL, NULL, NULL);
