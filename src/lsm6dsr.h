#ifndef _LSM6DSR_H
#define _LSM6DSR_H

#include <zephyr/kernel.h>
#include <stdint.h>
#include <zephyr/drivers/spi.h>
#include "lsm6dsr_reg.h"
#include "sensors.h"
#include <zephyr/pm/device.h>

#define FORMAT_FLOAT 0
#define FORMAT_INT16 1

#define ACC_BIT 0
#define GYR_BIT 1

#define LSM_FLOAT_MAX_EVENT_SIZE 15   /* 15 * 16 bytes = 240 */
#define LSM_INT16_MAX_EVENT_SIZE 40   /* 4 + 40 * 6 bytes = 244 */

extern int8_t init_lsm();

/* Everything that touches the sensor or the sample buffer runs in the system
 * workqueue, so the readout (send_data_lsm) never runs halfway through a
 * reconfiguration. Callers from other threads (BT RX: GATT writes,
 * connection callbacks) only queue a request with these functions. */

/* lsm_data.config was written: apply it */
extern void lsm_config_changed(void);
/* switch the sensor off (connection closed) */
extern void lsm_request_off(void);
/* a new measurement starts at start_ticks: drop the buffered samples and
 * every sample taken before that moment */
extern void lsm_restart(int64_t start_ticks);

/* FIFO mode for the motion datalogger (datalog workqueue only). While it
 * runs the live measurement is suspended; lsm_log_stop() applies the live
 * configuration again. sensors: BIT(ACC_BIT) | BIT(GYR_BIT); odr: ODR code
 * 1-5 (12.5-208 Hz); watermark in FIFO words. */
#define LSM_FIFO_WORD_SIZE 7
#define LSM_FIFO_TAG_GYRO  0x01
#define LSM_FIFO_TAG_ACC   0x02
extern int lsm_log_start(uint8_t sensors, uint8_t odr, uint8_t range_acc, uint8_t range_gyr,
                         uint16_t watermark, int8_t *freq_fine);
/* words in the FIFO, and whether samples were lost */
extern int lsm_log_fifo_status(uint16_t *level, bool *overrun);
/* count words of LSM_FIFO_WORD_SIZE bytes (tag, x, y, z) */
extern int lsm_log_fifo_read(uint8_t *words, uint16_t count);
extern void lsm_log_stop(void);

#define LSM_INT DT_NODELABEL(button0)

#endif