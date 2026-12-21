# rp2at-uart U5 task 3 (was settings_guard.cmake, U2): flash image guard. The program flash of the RP2040-Zero is split by
# include/rp2atu/flash_layout.h: the firmware image from 0 up to RP2ATU_FLASH_IMAGE_END (13F000h), the
# drive B: region above it, the settings sector at the top. Every firmware (bench, rp2atu, rp2atu_test) must end at or
# below RP2ATU_FLASH_IMAGE_END - else flashing it would overwrite B:, and the first start of a firmware with B: would
# erase-all the region and with it the running image. Usage:
#   cmake -DNM=<arm-none-eabi-nm> -DELF=<fw.elf> -DFLASH_SIZE=<bytes> -DLAYOUT_H=<flash_layout.h> -P flash_guard.cmake
# Checks: FLASH_SIZE (the board's) equals RP2ATU_FLASH_SIZE and the settings sector is its last 4 KB; the symbol
# __flash_binary_end (linker script) <= XIP_BASE + RP2ATU_FLASH_IMAGE_END. The numbers come from the header only.
# On failure the .uf2/.bin/.hex next to the ELF are deleted, so no flashable file of a too-big image (or a
# stale one of an earlier build) is left for a manual picotool load / drag-and-drop; CMakeLists.txt also runs the guard
# before pico_add_extra_outputs.
cmake_policy(VERSION 3.25)   # script mode (-P) starts with old policies otherwise (CMake 3.x)

set(XIP_BASE 0x10000000)
file(READ "${LAYOUT_H}" layout)
foreach(name RP2ATU_FLASH_SIZE RP2ATU_FLASH_B_BASE RP2ATU_FLASH_B_SIZE RP2ATU_FLASH_SETTINGS_BASE)
    if(NOT layout MATCHES "#define ${name} (0x[0-9a-fA-F]+)u")
        message(FATAL_ERROR "flash_guard: ${name} not found in ${LAYOUT_H}")
    endif()
    math(EXPR ${name} "${CMAKE_MATCH_1}")
endforeach()
if(NOT layout MATCHES "#define RP2ATU_FLASH_IMAGE_END RP2ATU_FLASH_B_BASE")
    message(FATAL_ERROR "flash_guard: RP2ATU_FLASH_IMAGE_END is no longer RP2ATU_FLASH_B_BASE - update flash_guard.cmake")
endif()
set(RP2ATU_FLASH_IMAGE_END ${RP2ATU_FLASH_B_BASE})
math(EXPR b_end "${RP2ATU_FLASH_B_BASE} + ${RP2ATU_FLASH_B_SIZE}")
math(EXPR settings_end "${RP2ATU_FLASH_SETTINGS_BASE} + 4096")
if(NOT FLASH_SIZE EQUAL RP2ATU_FLASH_SIZE OR NOT settings_end EQUAL RP2ATU_FLASH_SIZE
   OR NOT b_end EQUAL RP2ATU_FLASH_SETTINGS_BASE)
    message(FATAL_ERROR "flash_guard: flash map mismatch - board flash ${FLASH_SIZE} bytes, flash_layout.h: size "
                        "${RP2ATU_FLASH_SIZE}, B: ${RP2ATU_FLASH_B_BASE} + ${RP2ATU_FLASH_B_SIZE}, settings "
                        "${RP2ATU_FLASH_SETTINGS_BASE}")
endif()
execute_process(COMMAND ${NM} ${ELF} OUTPUT_VARIABLE syms RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "flash_guard: nm failed (${rc})")
endif()
if(NOT syms MATCHES "([0-9a-fA-F]+) [A-Za-z] __flash_binary_end")
    message(FATAL_ERROR "flash_guard: __flash_binary_end not found in ${ELF}")
endif()
set(end_hex "${CMAKE_MATCH_1}")
math(EXPR end_addr "0x${end_hex}")
math(EXPR limit "${XIP_BASE} + ${RP2ATU_FLASH_IMAGE_END}")
math(EXPR image_bytes "${end_addr} - ${XIP_BASE}")
math(EXPR room "${limit} - ${end_addr}")
get_filename_component(fw "${ELF}" NAME_WE)
if(end_addr GREATER limit)
    get_filename_component(elf_dir "${ELF}" DIRECTORY)
    foreach(ext uf2 bin hex)
        file(REMOVE "${elf_dir}/${fw}.${ext}")
    endforeach()
    math(EXPR over "${end_addr} - ${limit}")
    math(EXPR limit_off "${RP2ATU_FLASH_IMAGE_END}" OUTPUT_FORMAT HEXADECIMAL)
    message(FATAL_ERROR "flash_guard: ${fw}: the flash image ends at 0x${end_hex} (${image_bytes} bytes), ${over} bytes "
                        "into the drive B: region (the image must end at or below flash offset ${limit_off}, "
                        "include/rp2atu/flash_layout.h)")
endif()
math(EXPR room_kb "${room} / 1024")
message(STATUS "flash_guard: ${fw}: flash image ${image_bytes} bytes, ${room} bytes (${room_kb} KB) below the B: region")
