# Entry point of the Zephyr module (see module.yml).
add_subdirectory(../drivers ${CMAKE_CURRENT_BINARY_DIR}/drivers)
zephyr_include_directories(../include)
