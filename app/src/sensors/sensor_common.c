/*
 * Common part of all sensor modules, see sensor_common.h.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "sensors/sensor_common.h"

LOG_MODULE_REGISTER(sensors, CONFIG_PHYFOB_SENSORS_LOG_LEVEL);

K_THREAD_STACK_DEFINE(sensor_wq_stack, CONFIG_PHYFOB_SENSOR_WORKQ_STACK_SIZE);
static struct k_work_q sensor_wq;

static struct k_spinlock cfg_lock;
static atomic_t running;
static atomic_t init_status = ATOMIC_INIT(-EAGAIN);

static void init_work_handler(struct k_work *work);
static void cfg_work_handler(struct k_work *work);
static void stop_work_handler(struct k_work *work);
static void run_work_handler(struct k_work *work);
static void read_work_handler(struct k_work *work);

static K_WORK_DEFINE(init_work, init_work_handler);
static K_WORK_DEFINE(cfg_work, cfg_work_handler);
static K_WORK_DEFINE(stop_work, stop_work_handler);
static K_WORK_DEFINE(run_work, run_work_handler);
static K_WORK_DEFINE(read_work, read_work_handler);

/* One datalog readout at a time: request and result of read_work. */
static K_MUTEX_DEFINE(read_mutex);
static K_SEM_DEFINE(read_done, 0, 1);
static uint8_t read_mask;
static struct phyfob_sample read_sample;

struct k_work_q *phyfob_sensor_workq(void)
{
	return &sensor_wq;
}

bool phyfob_sensor_running(void)
{
	return atomic_get(&running) != 0;
}

int phyfob_sensor_init_status(void)
{
	return (int)atomic_get(&init_status);
}

const struct phyfob_sensor *phyfob_sensor_get(enum sensor_id id)
{
	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		if (sensor->id == id) {
			return sensor;
		}
	}
	return NULL;
}

size_t phyfob_sensor_get_config(const struct phyfob_sensor *sensor, uint8_t *buf, size_t size)
{
	k_spinlock_key_t key = k_spin_lock(&cfg_lock);
	size_t len = MIN(size, sensor->state->cfg_len);

	memcpy(buf, sensor->state->cfg, len);
	k_spin_unlock(&cfg_lock, key);
	return len;
}

int phyfob_sensor_merge_config(const struct phyfob_sensor *sensor, const uint8_t *data,
			       size_t len, size_t offset, struct sensor_cfg_msg *out)
{
	if (offset + len > PHYFOB_CFG_MAX_LEN) {
		return -EFBIG;
	}

	out->id = sensor->id;
	out->len = phyfob_sensor_get_config(sensor, out->raw, sizeof(out->raw));
	memset(&out->raw[out->len], 0, sizeof(out->raw) - out->len);
	memcpy(&out->raw[offset], data, len);
	out->len = MAX(out->len, offset + len);

	return sensor->ops->validate(out->raw, out->len);
}

void phyfob_sensor_publish(enum data_stream stream, const uint8_t *buf, uint16_t len)
{
	struct sensor_data_msg msg = {.stream = stream, .buf = buf, .len = len};

	if (!phyfob_sensor_running()) {
		return;
	}
	(void)zbus_chan_pub(&sensor_data_chan, &msg, PHYFOB_PUB_TIMEOUT);
}

int phyfob_sensor_read_all(uint8_t mask, struct phyfob_sample *out)
{
	int ret = 0;

	__ASSERT_NO_MSG(k_current_get() != k_work_queue_thread_get(&sensor_wq));

	k_mutex_lock(&read_mutex, K_FOREVER);
	read_mask = mask;
	k_sem_reset(&read_done);
	k_work_submit_to_queue(&sensor_wq, &read_work);
	if (k_sem_take(&read_done, K_SECONDS(CONFIG_PHYFOB_SENSOR_READ_TIMEOUT_S)) != 0) {
		ret = -EBUSY;
	} else {
		*out = read_sample;
	}
	k_mutex_unlock(&read_mutex);
	return ret;
}

/* --- work items, all running on the sensor work queue -------------------- */

static void init_work_handler(struct k_work *work)
{
	int status = 0;

	ARG_UNUSED(work);

	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		int ret = sensor->ops->init();

		sensor->state->ready = (ret == 0);
		if (ret != 0) {
			LOG_ERR("%s: init failed (%d)", sensor->name, ret);
			status = -EIO;
		}
	}
	atomic_set(&init_status, status);
}

static void cfg_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		struct phyfob_sensor_state *state = sensor->state;
		uint8_t cfg[PHYFOB_CFG_MAX_LEN];
		size_t len;
		bool pending;
		k_spinlock_key_t key = k_spin_lock(&cfg_lock);

		pending = state->cfg_pending;
		state->cfg_pending = false;
		len = state->cfg_len;
		memcpy(cfg, state->cfg, len);
		k_spin_unlock(&cfg_lock, key);

		if (pending && state->ready) {
			int ret = sensor->ops->apply_config(cfg, len);

			if (ret != 0) {
				LOG_ERR("%s: apply_config failed (%d)", sensor->name, ret);
			}
		}
	}
}

static void stop_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		struct phyfob_sensor_state *state = sensor->state;
		k_spinlock_key_t key = k_spin_lock(&cfg_lock);

		/* A read of the configuration now shows the sensor as off. */
		state->cfg[0] = 0;
		state->cfg_pending = false;
		k_spin_unlock(&cfg_lock, key);

		if (state->ready) {
			(void)sensor->ops->stop();
		}
	}
}

static void run_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		if (sensor->state->ready && sensor->ops->run_started != NULL) {
			sensor->ops->run_started();
		}
	}
	/* Only now may packets leave: everything collected before time zero
	 * has been thrown away. */
	atomic_set(&running, 1);
}

static void read_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	read_sample = (struct phyfob_sample){NAN, NAN, NAN, NAN};

	/* Sensors are visited in alphabetical order of their names, so the
	 * HDC1080 is read before the STCC4, which uses temperature and
	 * humidity to compensate its CO2 reading. */
	STRUCT_SECTION_FOREACH(phyfob_sensor, sensor) {
		if ((sensor->log_mask & read_mask) == 0 || !sensor->state->ready ||
		    sensor->ops->read_once == NULL) {
			continue;
		}
		int ret = sensor->ops->read_once(&read_sample);

		if (ret != 0) {
			LOG_WRN("%s: read_once failed (%d)", sensor->name, ret);
		}
	}
	k_sem_give(&read_done);
}

/* --- zbus listeners ------------------------------------------------------ */

static void sensor_cfg_cb(const struct zbus_channel *chan)
{
	const struct sensor_cfg_msg *msg = zbus_chan_const_msg(chan);
	const struct phyfob_sensor *sensor = phyfob_sensor_get(msg->id);

	if (sensor == NULL) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&cfg_lock);

	memcpy(sensor->state->cfg, msg->raw, msg->len);
	sensor->state->cfg_len = msg->len;
	sensor->state->cfg_pending = true;
	k_spin_unlock(&cfg_lock, key);

	k_work_submit_to_queue(&sensor_wq, &cfg_work);
}

static void conn_state_cb(const struct zbus_channel *chan)
{
	const struct conn_state_msg *msg = zbus_chan_const_msg(chan);

	if (!msg->connected) {
		atomic_set(&running, 0);
		k_work_submit_to_queue(&sensor_wq, &stop_work);
	}
}

static void run_ctrl_cb(const struct zbus_channel *chan)
{
	const struct run_ctrl_msg *msg = zbus_chan_const_msg(chan);

	if (msg->running) {
		k_work_submit_to_queue(&sensor_wq, &run_work);
	} else {
		atomic_set(&running, 0);
	}
}

ZBUS_LISTENER_DEFINE(sensors_cfg_lis, sensor_cfg_cb);
ZBUS_LISTENER_DEFINE(sensors_conn_lis, conn_state_cb);
ZBUS_LISTENER_DEFINE(sensors_run_lis, run_ctrl_cb);

ZBUS_CHAN_ADD_OBS(sensor_cfg_chan, sensors_cfg_lis, 0);
ZBUS_CHAN_ADD_OBS(conn_state_chan, sensors_conn_lis, 0);
ZBUS_CHAN_ADD_OBS(run_ctrl_chan, sensors_run_lis, 0);

static int sensors_init(void)
{
	const struct k_work_queue_config cfg = {.name = "sensors"};

	k_work_queue_start(&sensor_wq, sensor_wq_stack, K_THREAD_STACK_SIZEOF(sensor_wq_stack),
			   CONFIG_PHYFOB_SENSOR_WORKQ_PRIORITY, &cfg);

	/* The sensors are initialised on the work queue rather than here, so
	 * that a slow or missing sensor does not delay the start of
	 * advertising. */
	k_work_submit_to_queue(&sensor_wq, &init_work);
	return 0;
}

SYS_INIT(sensors_init, APPLICATION, CONFIG_PHYFOB_SENSORS_INIT_PRIORITY);
