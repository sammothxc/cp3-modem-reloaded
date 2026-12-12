cmake_minimum_required(VERSION 3.13)

# Use the toolchain/SDK installed by the Raspberry Pi Pico VS Code extension if present,
# otherwise set PICO_SDK_PATH yourself.
set(USERHOME $ENV{HOME})
set(sdkVersion 2.2.0)
set(toolchainVersion 14_2_Rel1)
set(picotoolVersion 2.2.0-a4)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()

set(PICO_BOARD pico2_w CACHE STRING "Board type")
include(pico_sdk_import.cmake)
project(p3modem C CXX ASM)
pico_sdk_init()

add_executable(p3modem
    src/main.c
    src/bus.c
    src/hal_pico.c
    src/net.c
    src/config.c
    src/uart8250.c
    src/modem.c
    src/slip.c
    src/nat.c
    src/gateway.c
)
pico_generate_pio_header(p3modem ${CMAKE_CURRENT_LIST_DIR}/src/bus.pio)
target_include_directories(p3modem PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
target_compile_definitions(p3modem PRIVATE
    PICO_BUILD=1
    FW_VERSION="0.2.0"
    CYW43_HOST_NAME="p3modem"
    PICO_STDIO_USB_STDOUT_TIMEOUT_US=2000
)
target_compile_options(p3modem PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(p3modem
    pico_stdlib
    pico_multicore
    hardware_pio
    hardware_dma
    hardware_flash
    pico_cyw43_arch_lwip_poll
)
pico_enable_stdio_usb(p3modem 1)
pico_enable_stdio_uart(p3modem 0)
pico_add_extra_outputs(p3modem)
