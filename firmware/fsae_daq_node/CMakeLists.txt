
# Copyright 2026 NXP
#
# SPDX-License-Identifier: BSD-3-Clause

cmake_minimum_required(VERSION 3.22.0)

cmake_path(APPEND conf_file_path ${CMAKE_CURRENT_LIST_DIR} ${board}_${core_id} prj.conf)
set(CONF_FILE ${conf_file_path} ${CONF_FILE})
include(${SdkRootDirPath}/cmake/extension/mcux.cmake)

project(fsae_daq_node LANGUAGES C CXX ASM PROJECT_BOARD_PORT_PATH ${board_root}/${board}/lwip_examples/lwip_ping/freertos)

include(${SdkRootDirPath}/CMakeLists.txt)


include("${board}_${core_id}/board_files.cmake")

mcux_add_source(
    SOURCES lwip_ping_freertos.c
)
mcux_add_macro(
    CC "-DUSE_RTOS=1\
       -DPRINTF_ADVANCED_ENABLE=1"
)

mcux_add_macro(
    TOOLCHAINS armgcc
    CC "-D_POSIX_SOURCE"
)

mcux_add_linker_symbol(
    SYMBOLS "__stack_size__=2048\
             __heap_size__=25600"
)

mcux_convert_binary(BINARY ${APPLICATION_BINARY_DIR}/${MCUX_SDK_PROJECT_NAME}.bin)

mcux_add_include(INCLUDES .)



# Microchip LAN8651 / OPEN Alliance TC6 driver
set(TC6_DIR "third_party/oa-tc6-lib/libtc6")

if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/${TC6_DIR}/src/tc6.c")
    message(FATAL_ERROR
        "OA-TC6 library not found at ${CMAKE_CURRENT_LIST_DIR}/${TC6_DIR}.\n"
        "Initialize the Git submodule: git submodule update --init --recursive")
endif()

mcux_add_source(
    BASE_PATH "${CMAKE_CURRENT_LIST_DIR}"
    SOURCES
        "${TC6_DIR}/src/tc6.c"
        "${TC6_DIR}/src/tc6-regs.c"
        "lan8651/lan8651_port.c"
)

mcux_add_include(
    BASE_PATH "${CMAKE_CURRENT_LIST_DIR}"
    INCLUDES
        "${TC6_DIR}/inc"
        "lan8651"
)
