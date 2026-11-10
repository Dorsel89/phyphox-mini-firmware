/*
 * Unit test of app/src/app/app_time.c: conversion of ticks into seconds
 * since time zero, and the storage of time zero.
 */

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

ZTEST_SUITE(app_time, NULL, NULL, NULL, NULL, NULL);
