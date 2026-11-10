/**
 * @file
 * @brief Public interface of the Bluetooth module.
 *
 * Most of the module is driven by events (see events/events.h). The few
 * functions below exist for callers that need an answer or back pressure,
 * which a one-way event cannot give.
 */

#ifndef PHYFOB_BLE_H_
#define PHYFOB_BLE_H_

#include <stdint.h>

#include <zephyr/kernel.h>

#include "events/events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Version of the BLE protocol, readable from characteristic cddf1021. */
#define PHYFOB_PROTOCOL_VERSION 2

/**
 * @brief Send one notification on a data characteristic.
 *
 * At most CONFIG_PHYFOB_BLE_TX_IN_FLIGHT notifications are handed to the
 * Bluetooth stack at a time. With K_NO_WAIT a packet that does not fit is
 * dropped and counted (live sensor data: late data is worthless). With a
 * timeout the call waits for a free slot instead (datalog readout: nothing
 * may get lost).
 *
 * @param stream  Data characteristic.
 * @param data    Payload, copied by the stack before the call returns.
 * @param len     Payload length; must not exceed ble_gatt_max_payload().
 * @param timeout How long to wait for a free slot.
 *
 * @retval 0         Handed to the stack.
 * @retval -ENOTCONN No connection.
 * @retval -EAGAIN   No free slot within the timeout (packet dropped).
 * @retval other     Error from bt_gatt_notify_cb(), e.g. -EINVAL if the
 *                   client has not subscribed.
 */
int ble_gatt_notify(enum data_stream stream, const void *data, uint16_t len,
		    k_timeout_t timeout);

/** @brief Largest notification payload of the current connection (MTU - 3), 0 if none. */
uint16_t ble_gatt_max_payload(void);

/** @brief Notifications dropped since the connection was established. */
uint32_t ble_gatt_dropped(void);

/**
 * @brief Ask for specific connection parameters (device settings, command 0x01).
 *
 * Overrides the automatic choice until the connection ends.
 *
 * @param interval_min Minimum connection interval in units of 1.25 ms.
 * @param interval_max Maximum connection interval in units of 1.25 ms.
 * @param latency      Peripheral latency in connection events.
 * @param timeout      Supervision timeout in units of 10 ms.
 */
void ble_conn_params_request(uint16_t interval_min, uint16_t interval_max, uint16_t latency,
			     uint16_t timeout);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_BLE_H_ */
