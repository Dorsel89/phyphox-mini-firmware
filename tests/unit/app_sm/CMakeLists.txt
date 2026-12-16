cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(app_sm)

# The firmware sources are compiled directly from app/, never copied.
set(APP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../../app/src)
target_include_directories(app PRIVATE ${APP_SRC})
target_sources(app PRIVATE src/main.c
	${APP_SRC}/events/events.c
	${APP_SRC}/app/app_sm.c
	${APP_SRC}/app/app_time.c
)
