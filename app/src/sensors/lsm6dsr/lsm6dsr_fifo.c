#include "sensors/lsm6dsr/lsm6dsr_fifo.h"

#include <string.h>

void lsm6dsr_fifo_asm_init(struct lsm6dsr_fifo_asm *a, uint8_t sensors)
{
	memset(a, 0, sizeof(*a));
	a->sensors = sensors & (LSM6DSR_FIFO_ACC | LSM6DSR_FIFO_GYR);
}

bool lsm6dsr_fifo_asm_word(struct lsm6dsr_fifo_asm *a, const uint8_t *word)
{
	uint8_t tag = word[0] >> 3;
	uint8_t cnt = (word[0] >> 1) & 0x03;
	uint8_t bit;
	uint8_t off;

	if (tag == LSM6DSR_FIFO_TAG_ACC && (a->sensors & LSM6DSR_FIFO_ACC)) {
		bit = LSM6DSR_FIFO_ACC;
		off = 0;
	} else if (tag == LSM6DSR_FIFO_TAG_GYRO && (a->sensors & LSM6DSR_FIFO_GYR)) {
		bit = LSM6DSR_FIFO_GYR;
		off = (a->sensors & LSM6DSR_FIFO_ACC) ? 6 : 0;
	} else {
		/* a sensor that is not recorded, or a word of another kind */
		return false;
	}

	/* A word of another sample time, or a second word of the same sensor,
	 * while the sample is incomplete: that sample lost a word. */
	if (a->have != 0 && (cnt != a->cnt || (a->have & bit))) {
		a->have = 0;
	}
	a->cnt = cnt;
	memcpy(&a->buf[off], &word[1], 6);
	a->have |= bit;

	if (a->have == a->sensors) {
		a->have = 0;
		return true;
	}
	return false;
}
