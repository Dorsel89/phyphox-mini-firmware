/*
 * Device name: "phyphox:mini " followed by either
 *  - a custom suffix stored with the settings subsystem (key "ble/name"), or
 *  - one or two letters and a two-digit number from the UICR register
 *    0x10001080, written once when the board is flashed for the first time
 *    (e.g. "A19" or "AB19").
 *
 * Firmware v1 kept a custom name in the UICR register 0x10001084. It is
 * still honoured as long as no name was stored by v2.
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <nrfx.h>

#include "ble/ble_internal.h"

LOG_MODULE_DECLARE(ble, CONFIG_PHYFOB_BLE_LOG_LEVEL);

#define NAME_PREFIX      "phyphox:mini "
#define NAME_SETTING_KEY "ble/name"

static char custom_suffix[BLE_NAME_SUFFIX_MAX + 1];

static bool suffix_valid(const char *suffix, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (!isprint((unsigned char)suffix[i])) {
			return false;
		}
	}
	return true;
}

/* Name v1 stored in UICR: four characters, last one in the lowest byte. */
static bool uicr_custom_suffix(char *out)
{
	uint32_t raw = NRF_UICR->CUSTOMER[1];
	char name[4] = {raw >> 24, (raw >> 16) & 0xff, (raw >> 8) & 0xff, raw & 0xff};

	if (raw == 0xffffffff || !suffix_valid(name, sizeof(name))) {
		return false;
	}
	memcpy(out, name, sizeof(name));
	out[sizeof(name)] = '\0';
	return true;
}

/* UICR word: first << 24 | letter << 16 | number. "first" is the first of two
 * letters ("AB19" = 0x41420013); 0x00 (all boards flashed before) or any
 * other non-printable byte means a single letter ("A19" = 0x00410013). */
static void serial_suffix(char *out, size_t size)
{
	uint32_t raw = NRF_UICR->CUSTOMER[0];
	uint16_t number = raw & 0xffff;
	char letter = (raw >> 16) & 0xff;
	char first = (raw >> 24) & 0xff;

	if (number == 0 || number == 0xffff || !isprint((unsigned char)letter)) {
		/* never programmed */
		snprintf(out, size, "#00");
	} else if (isprint((unsigned char)first) && first != ' ') {
		snprintf(out, size, "%c%c%02u", first, letter, number % 100);
	} else {
		snprintf(out, size, "%c%02u", letter, number % 100);
	}
}

void ble_name_apply(void)
{
	char name[sizeof(NAME_PREFIX) + BLE_NAME_SUFFIX_MAX];
	char suffix[BLE_NAME_SUFFIX_MAX + 1];

	if (custom_suffix[0] != '\0') {
		strcpy(suffix, custom_suffix);
	} else if (!uicr_custom_suffix(suffix)) {
		serial_suffix(suffix, sizeof(suffix));
	}

	/* No trailing newline any more (v1 appended one). */
	snprintf(name, sizeof(name), NAME_PREFIX "%s", suffix);
	(void)bt_set_name(name);
	LOG_INF("name \"%s\"", name);
}

int ble_name_set_suffix(const char *suffix, size_t len)
{
	int err;

	if (len > BLE_NAME_SUFFIX_MAX || !suffix_valid(suffix, len)) {
		return -EINVAL;
	}

	memcpy(custom_suffix, suffix, len);
	custom_suffix[len] = '\0';

	if (len == 0) {
		err = settings_delete(NAME_SETTING_KEY);
	} else {
		err = settings_save_one(NAME_SETTING_KEY, custom_suffix, len);
	}
	if (err != 0) {
		LOG_ERR("saving the name failed (%d)", err);
	}

	/* Takes effect in the GAP device name at once and in the advertising
	 * data when advertising starts the next time (after the disconnect). */
	ble_name_apply();
	return 0;
}

static int name_setting_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	ssize_t got;

	if (strcmp(key, "name") != 0 || len > BLE_NAME_SUFFIX_MAX) {
		return -ENOENT;
	}

	got = read_cb(cb_arg, custom_suffix, len);
	if (got < 0 || !suffix_valid(custom_suffix, got)) {
		custom_suffix[0] = '\0';
		return -EINVAL;
	}
	custom_suffix[got] = '\0';
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(ble, "ble", NULL, name_setting_set, NULL, NULL);
