/*
 * phyphox:mini firmware v2
 *
 * main() only reports that the system is up. The modules start themselves
 * through SYS_INIT() and talk to each other over zbus channels
 * (see src/events/events.h).
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <app_version.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

int main(void)
{
	LOG_INF("phyphox:mini firmware %s", APP_VERSION_STRING);
	return 0;
}
