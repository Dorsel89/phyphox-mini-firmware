/**
 * @file
 * @brief Putting LSM6DSR FIFO words together to samples (no hardware access).
 *
 * A FIFO word is 7 bytes: a tag byte, then x, y, z as int16 little endian.
 * Tag byte: bits 7..3 sensor tag (1 gyroscope, 2 accelerometer), bits 2..1
 * tag counter, bit 0 parity. Both sensors write one word each per sample
 * time, in either order; words of the same sample time carry the same tag
 * counter.
 *
 * With both sensors on, a sample is complete once a word of each has
 * arrived. A sample that lost a word (FIFO overrun) is dropped: the next
 * word with another tag counter starts a new one.
 */

#ifndef PHYFOB_LSM6DSR_FIFO_H_
#define PHYFOB_LSM6DSR_FIFO_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LSM6DSR_FIFO_WORD_SIZE 7

/** Sensor tags in bits 7..3 of the tag byte (enum lsm6dsr_fifo_tag_t). */
#define LSM6DSR_FIFO_TAG_GYRO 0x01
#define LSM6DSR_FIFO_TAG_ACC  0x02

/** Sensor bits, the same as the enable bits of cddf1002. */
#define LSM6DSR_FIFO_ACC 0x01
#define LSM6DSR_FIFO_GYR 0x02

struct lsm6dsr_fifo_asm {
	/** LSM6DSR_FIFO_* bits of the sensors in a sample. */
	uint8_t sensors;
	/** Bits of the sensors that are in buf already. */
	uint8_t have;
	/** Tag counter of the sample being put together. */
	uint8_t cnt;
	/** The sample: acceleration (6 bytes) before angular rate (6 bytes). */
	uint8_t buf[12];
};

/**
 * @brief Start putting samples together.
 * @param a       State.
 * @param sensors LSM6DSR_FIFO_* bits of the sensors whose words to expect.
 */
void lsm6dsr_fifo_asm_init(struct lsm6dsr_fifo_asm *a, uint8_t sensors);

/**
 * @brief Add one FIFO word.
 * @param a    State.
 * @param word LSM6DSR_FIFO_WORD_SIZE bytes as read from the FIFO.
 * @return true if a sample is complete; it is in a->buf
 *         (6 bytes per sensor, acceleration first) until the next call.
 */
bool lsm6dsr_fifo_asm_word(struct lsm6dsr_fifo_asm *a, const uint8_t *word);

#ifdef __cplusplus
}
#endif

#endif /* PHYFOB_LSM6DSR_FIFO_H_ */
