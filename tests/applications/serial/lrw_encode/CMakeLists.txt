cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test)

# The real LoRaWAN encoder of the serial application (app_lrw.c) with the slot store it reads.
# Config, device slots, data lock and the power readout are provided by the test.
set(SERIAL_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../applications/serial/src)

include_directories(${SERIAL_SRC})

target_sources(app PRIVATE ${SERIAL_SRC}/app_lrw.c)
target_sources(app PRIVATE ${SERIAL_SRC}/app_driver_store.c)
target_sources(app PRIVATE src/test_lrw_encode.c)

# ctr_power.h declares the LoRaWAN power encoders only with CONFIG_CTR_POWER_LRW. The real
# subsystem needs the hardware, so only the declarations are enabled; the test fakes them.
target_compile_definitions(app PRIVATE CONFIG_CTR_POWER_LRW=1)
