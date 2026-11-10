cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(phyphox_mini)

target_sources(app PRIVATE src/main.c)

# Every module lives in its own folder with its own CMakeLists.txt and
# Kconfig. Headers are included as "<module>/<header>.h".
target_include_directories(app PRIVATE src)

add_subdirectory(src/events)
add_subdirectory(src/app)
add_subdirectory(src/ble)
add_subdirectory(src/sensors)
add_subdirectory(src/datalog)
add_subdirectory(src/power)
add_subdirectory(src/fota)
