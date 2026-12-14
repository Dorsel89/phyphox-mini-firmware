#include "lsm6dsr.h"
#include "ble.h"
#include "datalog.h"

#include <zephyr/sys/atomic.h>

static const struct gpio_dt_spec lsmInt = GPIO_DT_SPEC_GET_OR(LSM_INT, gpios,{0});
static struct gpio_callback lsmInt_cb_data;

#define SPIOP	SPI_WORD_SET(8) | SPI_TRANSFER_MSB

struct spi_dt_spec spispec = SPI_DT_SPEC_GET(DT_NODELABEL(lsm6dsr), SPIOP, 0);


static int16_t data_raw_acceleration[3];
static int16_t data_raw_angular_rate[3];
static uint8_t whoamI, rst;
stmdev_ctx_t dev_ctx;

static void send_data_lsm(struct k_work *work);
static void adjust_lsm_configuration(struct k_work *work);
static uint8_t enable_lsm(uint8_t en);
static int32_t platform_write(void *handle, uint8_t reg, const uint8_t *bufp,
                              uint16_t len);
static int32_t platform_read(void *handle, uint8_t reg, uint8_t *bufp,
                             uint16_t len);
static void platform_delay(uint32_t ms);

/* Defined statically (not in the header, not with k_work_init) so there is
 * exactly one instance, ready before the first BLE callback can submit it. */
static K_WORK_DEFINE(work_lsm, send_data_lsm);
static K_WORK_DEFINE(config_work_lsm, adjust_lsm_configuration);

/* The configuration the sensor actually runs with. lsm_data.config is the
 * GATT value: the BT RX thread overwrites it at any time, before the new
 * settings are applied. Readout and unit conversion therefore use this copy,
 * which only adjust_lsm_configuration() (workqueue) updates. Otherwise a
 * sample taken in the old range was converted with the new one. */
static uint8_t lsm_cfg[7]; //enable, rate, range acc, range gyr, format, eventsize, average
static uint8_t *const lsm_en = &lsm_cfg[0];
static uint8_t *const lsm_rate = &lsm_cfg[1];
static uint8_t *const lsm_range_acc = &lsm_cfg[2];
static uint8_t *const lsm_range_gyr = &lsm_cfg[3];
static uint8_t *const lsm_format = &lsm_cfg[4];
static uint8_t *const lsm_event_size = &lsm_cfg[5];

/* Data-ready interrupts to ignore after the sensor was switched on. The
 * first one can still carry the output register from before (old range) or
 * a value that has not settled yet - seen as a full-scale first sample
 * after a settings change. A data-ready already queued before the change
 * also uses up one of them. Workqueue only. */
#define LSM_DISCARD_AFTER_ENABLE 2
static uint8_t lsm_discard;

/* Shared with the ISR (timestamp) and the BT RX thread (restart). */
static struct k_spinlock lsm_lock;
static int64_t lsm_start_ticks;
static bool lsm_restart_pending;

/* The sensor has two users: the live measurement (system workqueue) and the
 * motion datalogger (its own workqueue, see datalog.c). The mutex keeps
 * their SPI sequences apart. While lsm_log_active is set the datalogger owns
 * the sensor: the live side leaves it alone, and lsm_log_stop() applies the
 * live configuration again afterwards. */
static K_MUTEX_DEFINE(lsm_mutex);
static atomic_t lsm_log_active;

static void lsmDataReady(const struct device *dev, struct gpio_callback *cb,uint32_t pins)
{
    if (atomic_get(&lsm_log_active)) {
        /* FIFO watermark: the datalogger reads the FIFO */
        datalog_lsm_irq(k_uptime_ticks());
        return;
    }
    k_spinlock_key_t key = k_spin_lock(&lsm_lock);
    lsm_data.timestamp = k_uptime_ticks();
    k_spin_unlock(&lsm_lock, key);
	k_work_submit(&work_lsm);
}

uint8_t get_bit(uint8_t value, uint8_t n) {
    return (value >> n) & 1;
}

void lsm_config_changed(void){
    k_work_submit(&config_work_lsm);
}

void lsm_request_off(void){
    lsm_data.config[0] = 0;
    k_work_submit(&config_work_lsm);
}

/* Called from the run-control handler (BT RX thread). Resetting
 * event_number there directly raced with send_data_lsm(): blocked in an SPI
 * read, it incremented the counter again after the reset, so index 0 kept a
 * sample (value and timestamp) from before the start and was sent first. */
void lsm_restart(int64_t start_ticks){
    k_spinlock_key_t key = k_spin_lock(&lsm_lock);
    lsm_start_ticks = start_ticks;
    lsm_restart_pending = true;
    k_spin_unlock(&lsm_lock, key);
}

/* Runs in the system workqueue, like send_data_lsm(), so the readout never
 * sees a half-applied configuration. */
static void adjust_lsm_configuration_locked(void){
    enable_lsm(0);

    memcpy(lsm_cfg, lsm_data.config, sizeof(lsm_cfg));
    if(*lsm_format != FORMAT_INT16){
        *lsm_format = FORMAT_FLOAT;
    }
    /* event_size sizes the packet buffers: 0 or too large overran
     * data_float_format (stack) or acc_array/gyr_array. */
    uint8_t max_size = (*lsm_format == FORMAT_INT16) ? LSM_INT16_MAX_EVENT_SIZE
                                                     : LSM_FLOAT_MAX_EVENT_SIZE;
    if(*lsm_event_size < 1){
        *lsm_event_size = 1;
    }else if(*lsm_event_size > max_size){
        *lsm_event_size = max_size;
    }

    if(DEBUG){printk("new config:\n\r");};
    if(DEBUG){printk("0 enable: %i\n\r",*lsm_en);};
    if(DEBUG){printk("1 rate: %i\n\r", *lsm_rate);};
    if(DEBUG){printk("2 range acc: %i\n\r",*lsm_range_acc);};
    if(DEBUG){printk("3 range gyr: %i\n\r",*lsm_range_gyr);};
    if(DEBUG){printk("4 format: %i\n\r",*lsm_format);};
    if(DEBUG){printk("5 event size: %i\n\r",*lsm_event_size);};

    lsm_data.event_size = *lsm_event_size;
    lsm_data.event_number = 0;
    if(!*lsm_en){
        return; /* enable_lsm(0) already suspended the bus */
    }

    pm_device_action_run(spispec.bus, PM_DEVICE_ACTION_RESUME);
    lsm6dsr_xl_full_scale_set(&dev_ctx, *lsm_range_acc);
    lsm6dsr_gy_full_scale_set(&dev_ctx, *lsm_range_gyr);
    lsm_discard = LSM_DISCARD_AFTER_ENABLE;
    enable_lsm(*lsm_en);
}

static void adjust_lsm_configuration(struct k_work *work){
    k_mutex_lock(&lsm_mutex, K_FOREVER);
    /* while the datalogger records, the new settings wait in lsm_data.config
     * until lsm_log_stop() */
    if (!atomic_get(&lsm_log_active)) {
        adjust_lsm_configuration_locked();
    }
    k_mutex_unlock(&lsm_mutex);
}

float get_gyr_si(int16_t lsb){
    if(*lsm_range_gyr == LSM6DSR_125dps){
        return lsm6dsr_from_fs125dps_to_mdps(lsb)/1000.0;
    }else if(*lsm_range_gyr == LSM6DSR_250dps){
        return lsm6dsr_from_fs250dps_to_mdps(lsb)/1000.0;
    }else if(*lsm_range_gyr == LSM6DSR_500dps){
        return lsm6dsr_from_fs500dps_to_mdps(lsb)/1000.0;
    }else if(*lsm_range_gyr == LSM6DSR_1000dps){
        return lsm6dsr_from_fs1000dps_to_mdps(lsb)/1000.0;
    }else if(*lsm_range_gyr == LSM6DSR_2000dps){
        return lsm6dsr_from_fs2000dps_to_mdps(lsb)/1000.0;
    }else if(*lsm_range_gyr == LSM6DSR_4000dps){
        return lsm6dsr_from_fs4000dps_to_mdps(lsb)/1000.0;
    }
    return 0.0f;
}
/* Acceleration in m/s^2 for every range. The float packet builder uses
 * this as is - it used to multiply by 9.81 a second time, which made the
 * 2/4/8 g values 9.81 times too large while 16 g (converted to g only)
 * happened to come out right. */
float get_acc_si(int16_t lsb){
    if(*lsm_range_acc == LSM6DSR_2g){
        return lsm6dsr_from_fs2g_to_mg(lsb)*9.81/1000.0;
    }else if(*lsm_range_acc == LSM6DSR_4g){
        return lsm6dsr_from_fs4g_to_mg(lsb)*9.81/1000.0;
    }else if(*lsm_range_acc == LSM6DSR_8g){
        return lsm6dsr_from_fs8g_to_mg(lsb)*9.81/1000.0;
    }else if(*lsm_range_acc == LSM6DSR_16g){
        return lsm6dsr_from_fs16g_to_mg(lsb)*9.81/1000.0;
    }
    return 0.0f;
}
static void send_data_lsm_locked(void);

static void send_data_lsm(struct k_work *work){
    k_mutex_lock(&lsm_mutex, K_FOREVER);
    if (!atomic_get(&lsm_log_active)) {
        send_data_lsm_locked();
    }
    k_mutex_unlock(&lsm_mutex);
}

static void send_data_lsm_locked(void){
    k_spinlock_key_t key = k_spin_lock(&lsm_lock);
    int64_t sample_ticks = lsm_data.timestamp;
    int64_t start_ticks = lsm_start_ticks;
    bool restart = lsm_restart_pending;
    lsm_restart_pending = false;
    k_spin_unlock(&lsm_lock, key);

    if(restart){
        lsm_data.event_number = 0;
    }
    if(lsm_discard){
        lsm_discard--;
        return;
    }
    if(sample_ticks < start_ticks){
        return; /* taken before the measurement started */
    }
    /* same as run_time(), with the start copied together with the restart
     * flag above */
    float t = (float)((double)(sample_ticks - start_ticks)/RUN_TICKS_PER_SEC);

    if(get_bit(*lsm_en,ACC_BIT)){
        memset(data_raw_acceleration, 0x00, 3 * sizeof(int16_t));
        lsm6dsr_acceleration_raw_get(&dev_ctx, data_raw_acceleration);
        memcpy(&lsm_data.acc_array[lsm_data.event_number*3+0+2],&data_raw_acceleration[0],2*3);
        
        if(lsm_data.event_number==0 || *lsm_format == FORMAT_FLOAT){
            lsm_data.acc_time[lsm_data.event_number]=t;
        }
    }
    if(get_bit(*lsm_en,GYR_BIT)){
        memset(data_raw_angular_rate, 0x00, 3 * sizeof(int16_t));
        lsm6dsr_angular_rate_raw_get(&dev_ctx, data_raw_angular_rate);
        memcpy(&lsm_data.gyr_array[lsm_data.event_number*3+0+2],&data_raw_angular_rate[0],2*3);
        
        if(lsm_data.event_number==0 || *lsm_format == FORMAT_FLOAT){
            lsm_data.gyr_time[lsm_data.event_number]=t;
        }
    }    
    lsm_data.event_number++;
    if(lsm_data.event_number < lsm_data.event_size){
        return;
    }
    /* Always start a new packet here, whatever the format and enable bits:
     * the counter must never run past the buffers. */
    lsm_data.event_number = 0;

    //ACCELEROMETER
    if(get_bit(*lsm_en,ACC_BIT)){
        if(*lsm_format == FORMAT_INT16){
            memcpy(&lsm_data.acc_array[0],&lsm_data.acc_time[0],4);
            send_data(SENSOR_LSM6DSR_ACC_ID, &lsm_data.acc_array[0], lsm_data.event_size*6+4);           
        }else{
            float data_float_format[LSM_FLOAT_MAX_EVENT_SIZE*4];
            for(int i = 0; i<lsm_data.event_size;i++){
                data_float_format[i*4] = lsm_data.acc_time[i];
                
                data_float_format[i*4+1] = get_acc_si(lsm_data.acc_array[i*3+0+2]);
                data_float_format[i*4+2] = get_acc_si(lsm_data.acc_array[i*3+1+2]);
                data_float_format[i*4+3] = get_acc_si(lsm_data.acc_array[i*3+2+2]);
            }
            /* event_size*16, not a fixed 240: a constant length made every
             * packet look like 15 samples, so anything the loop had not
             * filled was decoded by the client as real measurements. */
            send_data(SENSOR_LSM6DSR_ACC_ID, &data_float_format[0], lsm_data.event_size*16);           
        }
    }
    if(get_bit(*lsm_en,GYR_BIT)){
        if(*lsm_format == FORMAT_INT16){
            memcpy(&lsm_data.gyr_array[0],&lsm_data.gyr_time[0],4);
            send_data(SENSOR_LSM6DSR_GYR_ID, &lsm_data.gyr_array[0], lsm_data.event_size*6+4);           
        }else{
            float data_float_format[LSM_FLOAT_MAX_EVENT_SIZE*4];
            for(int i = 0; i<lsm_data.event_size;i++){
                data_float_format[i*4] = lsm_data.gyr_time[i];                
                data_float_format[i*4+1] = get_gyr_si(lsm_data.gyr_array[i*3+0+2]);
                data_float_format[i*4+2] = get_gyr_si(lsm_data.gyr_array[i*3+1+2]);
                data_float_format[i*4+3] = get_gyr_si(lsm_data.gyr_array[i*3+2+2]);
            }
            send_data(SENSOR_LSM6DSR_GYR_ID, &data_float_format[0], lsm_data.event_size*16);           
        }
    }
}

int8_t configure_int(){
    uint8_t lsmResult;
    lsmResult = gpio_pin_configure_dt(&lsmInt, GPIO_INPUT);
    if (lsmResult != 0) {
		printk("Error %d: failed to configure %s pin %d\n\r",
		       lsmResult, lsmInt.port->name, lsmInt.pin);
		return lsmResult;
	}
    lsmResult = gpio_pin_interrupt_configure_dt(&lsmInt,GPIO_INT_EDGE_RISING);
	if (lsmResult != 0) {
		printk("Error %d: failed to configure interrupt on %s pin %d\n\r",
			lsmResult, lsmInt.port->name, lsmInt.pin);
		return lsmResult;
	}
    gpio_init_callback(&lsmInt_cb_data, lsmDataReady, BIT(lsmInt.pin));
    gpio_add_callback(lsmInt.port, &lsmInt_cb_data);

    return 0;
}


static int32_t platform_write(void *handle, uint8_t reg, const uint8_t *bufp,
                              uint16_t len){

    uint8_t address;
	struct spi_buf transmit_buffers[2];
	struct spi_buf_set transmit_buffer_set;
	int ret;

	address = reg;

	transmit_buffers[0].buf = &address;
	transmit_buffers[0].len = 1;
	transmit_buffers[1].buf = (uint8_t *)bufp;
	transmit_buffers[1].len = len;


	transmit_buffer_set.buffers = transmit_buffers;
	transmit_buffer_set.count = 2;

    ret = spi_write_dt(&spispec, &transmit_buffer_set);
    
	k_usleep(2);

    return 0;
    }

static int32_t platform_read(void *handle, uint8_t reg, uint8_t *bufp,
                             uint16_t len){

    int ret;

    uint8_t address[1];
	struct spi_buf transmit_buffer;
	struct spi_buf_set transmit_buffer_set;
	struct spi_buf receive_buffers[2];
	struct spi_buf_set receive_buffers_set;

	address[0] = (0x80 | reg);//set first bit to 1 for read mode!

	transmit_buffer.buf = address;
	transmit_buffer.len = sizeof(address);

	transmit_buffer_set.buffers = &transmit_buffer;
	transmit_buffer_set.count = 1;

	receive_buffers[0].buf = NULL;
	receive_buffers[0].len = 1;
	receive_buffers[1].buf = bufp;
	receive_buffers[1].len = len;

	receive_buffers_set.buffers = receive_buffers;
	receive_buffers_set.count = 2;

	ret = spi_transceive_dt(&spispec, &transmit_buffer_set, &receive_buffers_set);
    if (ret < 0) {
		printk("spi_transceive_dt() failed, err: %d", ret);
		return ret;
	}

	return ret;
}

static void platform_delay(uint32_t ms)
{
    k_msleep(ms);
}

/* The data-ready interrupt drives the whole readout, so it has to come from
 * a sensor that is running. With the accelerometer off its DRDY never fires
 * and gyro-only produced no data at all. With both on they share the ODR and
 * send_data_lsm() reads both per interrupt, so one source is enough - INT1
 * ORs the routed signals, and two near-simultaneous pulses would read some
 * samples twice. */
static void route_drdy(uint8_t en){
    lsm6dsr_pin_int1_route_t route;
    lsm6dsr_pin_int1_route_get(&dev_ctx, &route);
    route.int1_ctrl.int1_drdy_xl = get_bit(en, ACC_BIT);
    route.int1_ctrl.int1_drdy_g = !get_bit(en, ACC_BIT) && get_bit(en, GYR_BIT);
    lsm6dsr_pin_int1_route_set(&dev_ctx, &route);
}

static uint8_t enable_lsm(uint8_t en){
    pm_device_action_run(spispec.bus, PM_DEVICE_ACTION_RESUME);
    if(en == 0){
        lsm6dsr_xl_data_rate_set(&dev_ctx, LSM6DSR_XL_ODR_OFF);
        lsm6dsr_gy_data_rate_set(&dev_ctx, LSM6DSR_GY_ODR_OFF);
        pm_device_action_run(spispec.bus,PM_DEVICE_ACTION_SUSPEND);
        lsm_data.event_number = 0;
    }else{
        route_drdy(en);
        if(get_bit(en,ACC_BIT)){
            printk("set acc rate to %i \r\n",*lsm_rate);
            lsm6dsr_xl_data_rate_set(&dev_ctx, *lsm_rate);
        }else{
            lsm6dsr_xl_data_rate_set(&dev_ctx, LSM6DSR_XL_ODR_OFF);
        }
        if(get_bit(en,GYR_BIT)){
            lsm6dsr_gy_data_rate_set(&dev_ctx, *lsm_rate);
        }else{
            lsm6dsr_gy_data_rate_set(&dev_ctx, LSM6DSR_GY_ODR_OFF);
        }
    }
    return 0;
}

int8_t init_lsm(){
    printk("init function\r\n");
    
    dev_ctx.write_reg = platform_write;
    dev_ctx.read_reg = platform_read;
    dev_ctx.mdelay = platform_delay;
    //dev_ctx.handle = &SENSOR_BUS; //needed?

    lsm_data.event_number = 0;
    lsm_data.event_size = LSM_FLOAT_MAX_EVENT_SIZE;


    lsm6dsr_device_id_get(&dev_ctx, &whoamI);
    if (whoamI != LSM6DSR_ID){
        printk("LSM6DSR_ID not found. I got the id: %i \r\n", whoamI);
        return -1;
    }
    lsm6dsr_reset_set(&dev_ctx, PROPERTY_ENABLE);
    do {
    lsm6dsr_reset_get(&dev_ctx, &rst);
    } while (rst);

    configure_int();
    lsm6dsr_data_ready_mode_set(&dev_ctx,LSM6DSR_DRDY_PULSED);

    /* INT1 routing follows the enabled sensors, see route_drdy() */

    //int1_route.md1_cfg.int1_double_tap = PROPERTY_ENABLE;
    /* Disable I3C interface */
    lsm6dsr_i3c_disable_set(&dev_ctx, LSM6DSR_I3C_DISABLE);
    /* Enable Block Data Update */
    lsm6dsr_block_data_update_set(&dev_ctx, PROPERTY_DISABLE);
    /* Set Output Data Rate */
    lsm6dsr_xl_data_rate_set(&dev_ctx, LSM6DSR_XL_ODR_OFF);
    lsm6dsr_gy_data_rate_set(&dev_ctx, LSM6DSR_GY_ODR_OFF);
    /* Set full scale */
    lsm6dsr_xl_full_scale_set(&dev_ctx, LSM6DSR_4g);
    lsm6dsr_gy_full_scale_set(&dev_ctx, LSM6DSR_2000dps);
    /* Configure filtering chain(No aux interface)
    * Accelerometer - LPF1 + LPF2 path
    */
    //lsm6dsr_xl_hp_path_on_out_set(&dev_ctx, LSM6DSR_LP_ODR_DIV_100);
    lsm6dsr_xl_hp_path_on_out_set(&dev_ctx, LSM6DSR_HP_PATH_DISABLE_ON_OUT);
    
    lsm6dsr_xl_filter_lp2_set(&dev_ctx, PROPERTY_DISABLE);

    enable_lsm(0);

    return 0;
}

/* --- FIFO mode for the motion datalogger --------------------------------
 *
 * Called from the datalog workqueue only. The FIFO collects the samples in
 * stream (continuous) mode; INT1 signals the watermark, see lsmDataReady(). */

int lsm_log_start(uint8_t sensors, uint8_t odr, uint8_t range_acc, uint8_t range_gyr,
                  uint16_t watermark, int8_t *freq_fine)
{
    lsm6dsr_pin_int1_route_t route;
    uint8_t ff = 0;
    bool acc = sensors & BIT(ACC_BIT);
    bool gyr = sensors & BIT(GYR_BIT);

    k_mutex_lock(&lsm_mutex, K_FOREVER);
    atomic_set(&lsm_log_active, 1);
    pm_device_action_run(spispec.bus, PM_DEVICE_ACTION_RESUME);

    lsm6dsr_xl_data_rate_set(&dev_ctx, LSM6DSR_XL_ODR_OFF);
    lsm6dsr_gy_data_rate_set(&dev_ctx, LSM6DSR_GY_ODR_OFF);
    /* bypass mode empties the FIFO */
    lsm6dsr_fifo_mode_set(&dev_ctx, LSM6DSR_BYPASS_MODE);

    lsm6dsr_pin_int1_route_get(&dev_ctx, &route);
    route.int1_ctrl.int1_drdy_xl = 0;
    route.int1_ctrl.int1_drdy_g = 0;
    route.int1_ctrl.int1_fifo_th = 1;
    lsm6dsr_pin_int1_route_set(&dev_ctx, &route);

    lsm6dsr_xl_full_scale_set(&dev_ctx, range_acc);
    lsm6dsr_gy_full_scale_set(&dev_ctx, range_gyr);
    lsm6dsr_fifo_watermark_set(&dev_ctx, watermark);
    /* the batch rate codes 1-5 are the same as the ODR codes 1-5 */
    lsm6dsr_fifo_xl_batch_set(&dev_ctx, acc ? odr : LSM6DSR_XL_NOT_BATCHED);
    lsm6dsr_fifo_gy_batch_set(&dev_ctx, gyr ? odr : LSM6DSR_GY_NOT_BATCHED);
    lsm6dsr_fifo_mode_set(&dev_ctx, LSM6DSR_STREAM_MODE);

    lsm6dsr_odr_cal_reg_get(&dev_ctx, &ff);
    /* 8-bit two's complement in the register */
    *freq_fine = (int8_t)ff;

    lsm6dsr_xl_data_rate_set(&dev_ctx, acc ? odr : LSM6DSR_XL_ODR_OFF);
    lsm6dsr_gy_data_rate_set(&dev_ctx, gyr ? odr : LSM6DSR_GY_ODR_OFF);
    k_mutex_unlock(&lsm_mutex);
    return 0;
}

int lsm_log_fifo_status(uint16_t *level, bool *overrun)
{
    uint8_t s[2];
    int32_t err;

    k_mutex_lock(&lsm_mutex, K_FOREVER);
    err = lsm6dsr_read_reg(&dev_ctx, LSM6DSR_FIFO_STATUS1, s, sizeof(s));
    k_mutex_unlock(&lsm_mutex);
    if (err) {
        return -EIO;
    }
    *level = s[0] | ((s[1] & 0x03) << 8);
    /* FIFO_OVR_IA (bit 6) or OVER_RUN_LATCHED (bit 3) */
    *overrun = (s[1] & 0x48) != 0;
    return 0;
}

int lsm_log_fifo_read(uint8_t *words, uint16_t count)
{
    int32_t err = 0;

    k_mutex_lock(&lsm_mutex, K_FOREVER);
    /* one word per transfer: tag + 6 data bytes */
    for (uint16_t i = 0; i < count && err == 0; i++) {
        err = lsm6dsr_read_reg(&dev_ctx, LSM6DSR_FIFO_DATA_OUT_TAG, &words[i * LSM_FIFO_WORD_SIZE],
                               LSM_FIFO_WORD_SIZE);
    }
    k_mutex_unlock(&lsm_mutex);
    return err ? -EIO : 0;
}

void lsm_log_stop(void)
{
    lsm6dsr_pin_int1_route_t route;

    k_mutex_lock(&lsm_mutex, K_FOREVER);
    pm_device_action_run(spispec.bus, PM_DEVICE_ACTION_RESUME);
    lsm6dsr_xl_data_rate_set(&dev_ctx, LSM6DSR_XL_ODR_OFF);
    lsm6dsr_gy_data_rate_set(&dev_ctx, LSM6DSR_GY_ODR_OFF);
    lsm6dsr_fifo_xl_batch_set(&dev_ctx, LSM6DSR_XL_NOT_BATCHED);
    lsm6dsr_fifo_gy_batch_set(&dev_ctx, LSM6DSR_GY_NOT_BATCHED);
    lsm6dsr_fifo_mode_set(&dev_ctx, LSM6DSR_BYPASS_MODE);
    lsm6dsr_pin_int1_route_get(&dev_ctx, &route);
    route.int1_ctrl.int1_fifo_th = 0;
    lsm6dsr_pin_int1_route_set(&dev_ctx, &route);
    pm_device_action_run(spispec.bus, PM_DEVICE_ACTION_SUSPEND);
    atomic_set(&lsm_log_active, 0);
    k_mutex_unlock(&lsm_mutex);

    /* whatever the app configured meanwhile (or "off" after a disconnect) */
    k_work_submit(&config_work_lsm);
}