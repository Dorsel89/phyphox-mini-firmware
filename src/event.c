#include "event.h"
#include "lsm6dsr.h"

bool RESETTED = true;

/* written by the BT RX thread, read by the workqueue and ISRs: a 64-bit
 * value is not written atomically on the Cortex-M4 */
static struct k_spinlock start_lock;
static int64_t start_ticks_value;

int64_t run_start_ticks(void){
    k_spinlock_key_t key = k_spin_lock(&start_lock);
    int64_t v = start_ticks_value;
    k_spin_unlock(&start_lock, key);
    return v;
}

float run_time(int64_t ticks){
    return (float)((double)(ticks - run_start_ticks()) / RUN_TICKS_PER_SEC);
}

extern void phyphox_event_received(){
    printk("PHYPHOX EVENTHANDLER\r\n");
    /*
    00: Pause
    01: Play
    02: Clear
    FF: Sync
    */

    if(event_data.config[0]==0x01 && RESETTED){
        int64_t start_ticks = k_uptime_ticks();
        k_spinlock_key_t key = k_spin_lock(&start_lock);
        start_ticks_value = start_ticks;
        k_spin_unlock(&start_lock, key);
        RESETTED=false;

        /* room for improvement*/
        bmp_data.current_event = 0;
        /* not lsm_data.event_number = 0 here: that raced with the readout
         * in the workqueue, see lsm_restart() */
        lsm_restart(start_ticks);
        event_data.RUNNING = true;
        printk("global reset\r\n");
    }
    if(event_data.config[0]==0x02){
        RESETTED=true;
        event_data.RUNNING = false;
        //bmp_data.current_event = 0;
        //lsm_data.event_number = 0;
    }
};