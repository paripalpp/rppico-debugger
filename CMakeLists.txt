cmake_minimum_required(VERSION 3.13)

# pico-sdk 2.2.0 (TinyUSB 0.18) を想定
if(NOT DEFINED PICO_SDK_PATH)
    set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
endif()
if(NOT PICO_SDK_PATH)
    message(FATAL_ERROR "PICO_SDK_PATH を指定してください")
endif()
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(rp2040_swd_probe C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(swd_probe
    src/main.c
    src/probe_io.c
    src/swd.c
    src/dap.c
    src/usb_dap.c
    src/usb_descriptors.c
    src/uart_bridge.c
    src/target_sense.c
    src/led.c
    src/target_swd.c
    src/stm32g4.c
    src/flasher.c
    src/vfat.c
    src/usb_msc.c
    src/image_store.c
)
pico_generate_pio_header(swd_probe ${CMAKE_CURRENT_LIST_DIR}/src/swd.pio)
target_include_directories(swd_probe PRIVATE src)
target_compile_options(swd_probe PRIVATE -Wall -Wextra)
target_link_libraries(swd_probe
    pico_stdlib
    pico_unique_id
    hardware_pio
    hardware_clocks
    hardware_uart
    hardware_adc
    hardware_flash
    hardware_sync
    tinyusb_device
)
pico_add_extra_outputs(swd_probe)
