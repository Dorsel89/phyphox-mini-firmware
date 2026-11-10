target_sources(app PRIVATE sensor_common.c)

# The sensor modules register themselves in an iterable section in ROM.
zephyr_linker_sources(SECTIONS sensor_sections.ld)
zephyr_iterable_section(NAME phyfob_sensor GROUP RODATA_REGION SUBALIGN 4)

add_subdirectory_ifdef(CONFIG_PHYFOB_SENSOR_BMP581 bmp581)
add_subdirectory_ifdef(CONFIG_PHYFOB_SENSOR_LSM6DSR lsm6dsr)
add_subdirectory_ifdef(CONFIG_PHYFOB_SENSOR_HDC1080 hdc1080)
add_subdirectory_ifdef(CONFIG_PHYFOB_SENSOR_STCC4 stcc4)
