cmake_minimum_required(VERSION 3.13)

# Pull in SDK dependencies
include(pico_sdk_import.cmake)

# Initialize the SDK
project(sdcard_spi C CXX ASM)
pico_sdk_init()

add_library(sdcard STATIC
    sdcard.c
)

target_include_directories(sdcard PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(sdcard
    pico_stdlib
    hardware_spi
)

add_executable(test
    main.c
)

target_link_libraries(test
    sdcard
    pico_stdlib
)

# Enable USB stdio for the demo
pico_enable_stdio_usb(test 1)
pico_enable_stdio_uart(test 0)

# Create extra output files (hex/bin/uf2)
pico_add_extra_outputs(test)
