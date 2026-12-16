cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(sensor_config)

# The firmware sources are compiled directly from app/, never copied.
set(APP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../../app/src)
target_include_directories(app PRIVATE ${APP_SRC})
target_sources(app PRIVATE src/main.c
	${APP_SRC}/sensors/bmp581/bmp581_cfg.c
	${APP_SRC}/sensors/hdc1080/hdc1080_cfg.c
	${APP_SRC}/sensors/lsm6dsr/lsm6dsr_cfg.c
	${APP_SRC}/sensors/stcc4/stcc4_cfg.c
	${APP_SRC}/sensors/sensor_common.c
	${APP_SRC}/events/events.c
)

# Same linker section as app/src/sensors/CMakeLists.txt: the fake sensor of
# the test registers itself with PHYFOB_SENSOR_DEFINE() in it.
zephyr_linker_sources(SECTIONS ${APP_SRC}/sensors/sensor_sections.ld)
zephyr_iterable_section(NAME phyfob_sensor GROUP RODATA_REGION SUBALIGN 4)
