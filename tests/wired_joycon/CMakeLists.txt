cmake_minimum_required(VERSION 3.13)
set(CMAKE_C_STANDARD 11)

if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
set(PICO_BOARD pico_w CACHE STRING "Board type")

include(${CMAKE_CURRENT_LIST_DIR}/../../pico_sdk_import.cmake)
project(wired_joycon C CXX ASM)
pico_sdk_init()

# joycon.c is compiled straight from src, unmodified
set(MAIN_SRC ${CMAKE_CURRENT_LIST_DIR}/../../src)

add_executable(wired_joycon main.c wired_protocol.c capture.c ${MAIN_SRC}/joycon.c)
set_source_files_properties(${MAIN_SRC}/joycon.c PROPERTIES
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/quiet_joycon.h")
target_include_directories(wired_joycon PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${MAIN_SRC})
# a serial port that nobody is reading must not stall the protocol
target_compile_definitions(wired_joycon PRIVATE PICO_STDIO_USB_STDOUT_TIMEOUT_US=1000)
pico_enable_stdio_uart(wired_joycon 0)
pico_enable_stdio_usb(wired_joycon 1)
target_link_libraries(wired_joycon pico_stdlib pico_multicore pico_unique_id hardware_uart
    hardware_pio hardware_dma hardware_clocks pico_rand)
pico_add_extra_outputs(wired_joycon)
