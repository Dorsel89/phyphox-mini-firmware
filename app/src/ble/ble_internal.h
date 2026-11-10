/**
 * @file
 * @brief Interfaces between the source files of the Bluetooth module.
 */

#ifndef PHYFOB_BLE_INTERNAL_H_
#define PHYFOB_BLE_INTERNAL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>

#include "events/events.h"

/** All phyphox:mini UUIDs share this base; only the first 32 bits differ. */
#define PHYFOB_UUID_ENCODE(_first) \
	BT_UUID_128_ENCODE(_first, 0x30f7, 0x4671, 0x8b43, 0x5e40ba53514a)

/* ble_core.c */

/**
 * @brief Current connection with a reference taken, NULL if not connected.
 *
 * The caller has to release it with bt_conn_unref().
 */
struct bt_conn *ble_conn_ref(void);

/* device_name.c */

/** Longest name: "phyphox:mini " plus up to 8 characters. */
#define BLE_NAME_SUFFIX_MAX 8

/** @brief Give the Bluetooth stack the device name (custom or serial number). */
void ble_name_apply(void);

/**
 * @brief Store a custom name suffix; an empty one restores the default.
 * @return 0, -EINVAL for characters that are not printable ASCII.
 */
int ble_name_set_suffix(const char *suffix, size_t len);

/* gatt.c */

/** @brief A connection was established: reset flow control and counters. */
void ble_gatt_connected(void);

/* device_settings.c */

/** @brief Handle a write to the device settings characteristic (cddf1022). */
int ble_device_settings_write(const uint8_t *data, size_t len);

#endif /* PHYFOB_BLE_INTERNAL_H_ */
