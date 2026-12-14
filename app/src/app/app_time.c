#include "app/app_time.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

/* Written by the state machine, read by the sensor work queue. A 64 bit
 * value is not read atomically on a 32 bit core, hence the lock. */
static struct k_spinlock lock;
static int64_t t0;

void app_time_set_t0(int64_t t0_ticks)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	t0 = t0_ticks;
	k_spin_unlock(&lock, key);
}

int64_t app_time_get_t0(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	int64_t val = t0;

	k_spin_unlock(&lock, key);
	return val;
}

float app_time_ticks_to_s(int64_t ticks, int64_t t0_ticks, uint32_t ticks_per_s)
{
	int64_t delta = ticks - t0_ticks;
	int64_t whole = delta / ticks_per_s;
	int64_t frac = delta % ticks_per_s;

	/* Whole seconds and the fraction are converted separately: this needs
	 * no double arithmetic (software emulated on the Cortex-M4F) and loses
	 * nothing that a float could hold anyway. */
	return (float)whole + (float)frac / (float)ticks_per_s;
}

float app_time_from_ticks(int64_t ticks)
{
	return app_time_ticks_to_s(ticks, app_time_get_t0(),
				   CONFIG_SYS_CLOCK_TICKS_PER_SEC);
}

float app_time_since_start(void)
{
	return app_time_from_ticks(k_uptime_ticks());
}

/* 2020-01-01 and 2100-01-01 as Unix time in milliseconds */
#define UTC_MS_MIN 1577836800000LL
#define UTC_MS_MAX 4102444800000LL

/* event type, experiment time, system time */
#define EVENT_LEN        17
#define EVENT_SYSTEM_POS 9

bool app_time_utc_from_event(const uint8_t *buf, size_t len, int64_t *utc_ms)
{
	int64_t val;

	if (len < EVENT_LEN) {
		return false;
	}
	val = (int64_t)sys_get_be64(&buf[EVENT_SYSTEM_POS]);
	if (val < UTC_MS_MIN || val >= UTC_MS_MAX) {
		val = (int64_t)sys_get_le64(&buf[EVENT_SYSTEM_POS]);
	}
	if (val < UTC_MS_MIN || val >= UTC_MS_MAX) {
		return false;
	}
	*utc_ms = val;
	return true;
}
