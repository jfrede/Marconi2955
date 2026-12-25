# Firmware for the RP2350 board in the 8085 socket.
#
#   cmake -B build -DPICO_BOARD=marconi2955_cpu          # the instrument board
#   cmake -B build -DPICO_BOARD=pimoroni_pico_plus2_rp2350  # bus test on the bench
#   cmake --build build
#
# PICO_SDK_PATH must point to the Pico SDK (2.3.0 or later).
cmake_minimum_required(VERSION 3.13)

list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
if(NOT PICO_BOARD)
    set(PICO_BOARD marconi2955_cpu)
endif()

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(marconi2955 C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(FW ${CMAKE_CURRENT_LIST_DIR}/..)

option(HAL_PROTECT_EEPROM "Let the firmware refuse writes to the calibration data in the EEPROM" OFF)

# What both programs need: the bus master and the start-up.
add_library(bus INTERFACE)
target_sources(bus INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/board.c
    ${CMAKE_CURRENT_LIST_DIR}/hal_rp2350.c
    ${CMAKE_CURRENT_LIST_DIR}/reboot.c
    ${FW}/hal_common.c
    ${FW}/hal_screen.c)
target_link_libraries(bus INTERFACE pico_stdlib hardware_pio hardware_watchdog)

# reboot.c handles the reboots over USB (picotool -f, 1200 baud) in place of the SDK.
target_compile_definitions(bus INTERFACE
    PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=0
    PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=0)

function(add_program name)
    pico_generate_pio_header(${name} ${CMAKE_CURRENT_LIST_DIR}/bus.pio)
    target_compile_options(${name} PRIVATE -Wall -Wextra)
    target_link_libraries(${name} bus)
    pico_enable_stdio_usb(${name} 1)
    pico_enable_stdio_uart(${name} 0)
    # The boot ROM checks this hash at every start. If an update was cut short, it waits in the USB boot
    # loader for the next one. Half a program could hang there, out of reach of the BOOTSEL button.
    pico_hash_binary(${name})
    pico_add_extra_outputs(${name})
endfunction()

add_executable(bustest ${CMAKE_CURRENT_LIST_DIR}/bustest.c)
add_program(bustest)

# The firmware itself waits for the instrument's signals, so only build it for the real board.
if(PICO_BOARD STREQUAL "marconi2955_cpu")
    add_executable(marconi2955
        ${CMAKE_CURRENT_LIST_DIR}/main.c ${CMAKE_CURRENT_LIST_DIR}/serial.c ${CMAKE_CURRENT_LIST_DIR}/store.c
        ${FW}/adc.c ${FW}/afcounter.c ${FW}/ar488.c ${FW}/app.c ${FW}/bargraph.c ${FW}/control.c ${FW}/format.c
        ${FW}/gpib.c ${FW}/ham.c ${FW}/help.c ${FW}/keys.c ${FW}/leds.c ${FW}/level.c ${FW}/meter.c
        ${FW}/modulation.c ${FW}/overload.c ${FW}/params.c ${FW}/readings.c ${FW}/response.c
        ${FW}/regmenu.c ${FW}/rfcounter.c ${FW}/scope.c ${FW}/screen.c ${FW}/selftest.c ${FW}/sensitivity.c
        ${FW}/service.c ${FW}/settings.c ${FW}/shack.c ${FW}/synth.c ${FW}/tones.c ${FW}/tx.c)
    target_link_libraries(marconi2955 m pico_flash hardware_flash)
    target_compile_definitions(marconi2955 PRIVATE HAL_PROTECT_EEPROM=$<BOOL:${HAL_PROTECT_EEPROM}>)

    # The last 4 KB sector of the flash holds the frequency response table (store.c). The program's
    # flash region ends before it, so the linker fails if the program would grow into it.
    set(PICO_FLASH_SIZE_BYTES_STRING "(${PICO_FLASH_SIZE_BYTES}) - 4096")
    set(STORE_LINK_DIR ${CMAKE_CURRENT_BINARY_DIR}/store_link)
    configure_file(${PICO_SDK_PATH}/src/rp2_common/pico_standard_link/pico_flash_region.template.ld
        ${STORE_LINK_DIR}/pico_flash_region.ld)
    pico_add_linker_script_override_path(marconi2955 ${STORE_LINK_DIR} FILES pico_flash_region.ld)

    # The version on the HELP page, looked up at every build.
    set(VERSION_DIR ${CMAKE_CURRENT_BINARY_DIR}/version)
    file(MAKE_DIRECTORY ${VERSION_DIR})
    add_custom_target(version_header BYPRODUCTS ${VERSION_DIR}/version.h
        COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../version.sh ${VERSION_DIR}/version.h)
    add_dependencies(marconi2955 version_header)
    target_include_directories(marconi2955 PRIVATE ${VERSION_DIR})
    add_program(marconi2955)
endif()
