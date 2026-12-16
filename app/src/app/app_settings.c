/*
 * Persistent settings (Zephyr settings subsystem, NVS backend, partition
 * "storage" on the external flash).
 *
 * Modules register their keys with SETTINGS_STATIC_HANDLER_DEFINE() and
 * store values with settings_save_one(). This file only brings the
 * subsystem up and loads everything once, before the other modules start.
 *
 *   key           owner      content
 *   ble/name      ble        custom device name suffix
 *   datalog/cfg   datalog    sensor mask, interval, running, BTHome
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/storage/flash_map.h>

LOG_MODULE_REGISTER(app_settings, CONFIG_PHYFOB_APP_LOG_LEVEL);

static int app_settings_init(void)
{
	int err = settings_subsys_init();

	if (err != 0) {
		/* A device that ran firmware v1 has old log data where v2
		 * keeps its settings. Wipe the partition once and retry. */
		const struct flash_area *fa;

		LOG_WRN("settings storage unusable (%d), erasing it", err);
		if (flash_area_open(PARTITION_ID(storage_partition), &fa) == 0) {
			(void)flash_area_erase(fa, 0, fa->fa_size);
			flash_area_close(fa);
		}
		err = settings_subsys_init();
	}
	if (err != 0) {
		LOG_ERR("settings unavailable (%d)", err);
		return 0; /* run with defaults rather than not at all */
	}

	(void)settings_load();
	return 0;
}

SYS_INIT(app_settings_init, APPLICATION, CONFIG_PHYFOB_SETTINGS_INIT_PRIORITY);
