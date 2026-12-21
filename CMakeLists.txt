cmake_minimum_required(VERSION 3.25)

set(RP2ATU_SYS_KHZ 200000 CACHE STRING "Start system clock of the bench in kHz (200000 or 252000)")
option(RP2ATU_HOST "Host build (unit tests) instead of the firmware" OFF)
# The version, one place for both project() calls (cmake/version.cmake: banner, CDC start line, picotool info)
set(RP2ATU_PROJECT_VERSION 1.0.0)

if(RP2ATU_HOST)
    project(rp2at_uart VERSION ${RP2ATU_PROJECT_VERSION} LANGUAGES C)
else()
    # The author's RP2040-Zero board. Start clock RP2ATU_SYS_KHZ (default 200000, 252000 possible) is set in main_bench.c.
    set(PICO_BOARD waveshare_rp2040_zero)
    # Pico SDK (tested with 2.3.1): PICO_SDK_PATH from the environment or the cache; pico_sdk_import.cmake (an unchanged
    # copy from the SDK) can also fetch it with -DPICO_SDK_FETCH_FROM_GIT=ON. Toolchain, picotool and pioasm as the SDK
    # finds them (PICO_TOOLCHAIN_PATH, picotool_DIR, pioasm_DIR or PATH).
    include(${CMAKE_CURRENT_LIST_DIR}/pico_sdk_import.cmake)
    project(rp2at_uart VERSION ${RP2ATU_PROJECT_VERSION} LANGUAGES C CXX ASM)
    # No build-machine paths in the images (__FILE__ of the SDK assertions, debug info): the trees get short names.
    # GCC uses the last matching map, so the more specific trees come later (build dir inside the source tree, an SDK
    # inside either).
    add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}=rp2at-uart -ffile-prefix-map=${CMAKE_BINARY_DIR}=build
                        -ffile-prefix-map=${PICO_SDK_PATH}=pico-sdk)
    pico_sdk_init()
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Python launcher for the generator scripts: "py" on a Windows build host, "python3" elsewhere
if(CMAKE_HOST_WIN32)
    set(RP2ATU_PYTHON_DEFAULT py)
else()
    set(RP2ATU_PYTHON_DEFAULT python3)
endif()
set(RP2ATU_PYTHON "${RP2ATU_PYTHON_DEFAULT}" CACHE STRING "Python launcher for the tools/ scripts")

# FreeDOS 1.4 + GW-BASIC (third_party/, tools/fetch_third_party.py) and the boot floppy rule, host and firmware
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/bootdisk.cmake)

# BIOS ROM: tools/mkbios.py --at generates the 64 KB AT system ROM stub plus its callback entry table as C
# sources into the build dir (never committed); input font tools/data/font_cp437_8x8.c. The generated symbols are
# rp2at_bios_rom, ...; the header lands at generated/rp2atu/bios_rom.h.
set(RP2ATU_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(BIOS_ROM_C "${RP2ATU_GENERATED_DIR}/bios_rom.c")
set(BIOS_ROM_H "${RP2ATU_GENERATED_DIR}/rp2atu/bios_rom.h")
# The version (project VERSION): generated/rp2atu/version.h, picotool info (cmake/version.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake)
add_custom_command(
    OUTPUT ${BIOS_ROM_C} ${BIOS_ROM_H}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RP2ATU_GENERATED_DIR}/rp2atu
    COMMAND ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkbios.py --at ${BIOS_ROM_C} ${BIOS_ROM_H}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkbios.py ${CMAKE_CURRENT_SOURCE_DIR}/tools/data/font_cp437_8x8.c
    COMMENT "Generating the BIOS ROM (tools/mkbios.py --at)")

# Core: plain C11, no Pico SDK dependency (host-testable)
# (the 80286 emulator files are portable C and are compiled for the Pico as well; the bench links only what it
# references, so its size is unchanged)
file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/core/*.c)
add_library(rp2atu_core STATIC ${CORE_SOURCES} ${BIOS_ROM_C})
target_include_directories(rp2atu_core PUBLIC include ${RP2ATU_GENERATED_DIR})
target_compile_options(rp2atu_core PRIVATE -Wall -Wextra -Werror)
set_target_properties(rp2atu_core PROPERTIES C_EXTENSIONS OFF)

# The core without the CPU sources, for the -O2 unity builds (src/core_unity/cpu_unity.c includes every
# src/core/cpu*.c - list new ones there): rp2atu_core_opt on the host, rp2atu_core_board for the firmware.
set(CORE_NONCPU_SOURCES ${CORE_SOURCES})
list(FILTER CORE_NONCPU_SOURCES EXCLUDE REGEX "/cpu[^/]*\.c$")

if(RP2ATU_HOST)
    enable_testing()
    add_library(unity STATIC lib/unity/unity.c)
    target_include_directories(unity PUBLIC lib/unity)
    # Boot sector test programs (tools/mktestprogs.py, generated into the build dir like the BIOS ROM), used by the unit
    # tests.
    set(TESTPROGS_C "${RP2ATU_GENERATED_DIR}/testprogs.c")
    set(TESTPROGS_H "${RP2ATU_GENERATED_DIR}/testprogs.h")
    add_custom_command(
        OUTPUT ${TESTPROGS_C} ${TESTPROGS_H}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RP2ATU_GENERATED_DIR}
        COMMAND ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/mktestprogs.py ${TESTPROGS_C} ${TESTPROGS_H}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/mktestprogs.py ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkbios.py
        COMMENT "Generating the boot sector test programs (tools/mktestprogs.py)")

    file(GLOB UNIT_TEST_SOURCES CONFIGURE_DEPENDS test/unit/test_*.c)
    set(UNIT_TEST_EXTRA_SOURCES test/unit/main_host.c ${TESTPROGS_C})
    add_executable(unit_tests ${UNIT_TEST_SOURCES} ${UNIT_TEST_EXTRA_SOURCES})
    target_include_directories(unit_tests PRIVATE test/unit)
    target_link_libraries(unit_tests rp2atu_core unity)
    target_compile_options(unit_tests PRIVATE -Wall -Wextra)
    add_test(NAME unit_tests COMMAND unit_tests)

    # The host cores count REP string ops / memory accesses (cpu_t.str_stats, mem_stats).
    target_compile_definitions(rp2atu_core PUBLIC RP2AT_STRING_STATS)

    # Second copy of the core at -O2 (host preset is Debug): the CPU as a unity build (CORE_NONCPU_SOURCES above), the
    # rest individually. Used by unit_tests_opt and shift_check.
    add_library(rp2atu_core_opt STATIC src/core_unity/cpu_unity.c ${CORE_NONCPU_SOURCES} ${BIOS_ROM_C})
    target_compile_definitions(rp2atu_core_opt PUBLIC RP2AT_STRING_STATS)
    target_include_directories(rp2atu_core_opt PUBLIC include ${RP2ATU_GENERATED_DIR})
    target_compile_options(rp2atu_core_opt PRIVATE -Wall -Wextra -Werror -O2)
    # Windows x64: longjmp (286 faults) unwinds through SEH; GCC's hot/cold splitting at -O2 leaves the .cold parts
    # without usable unwind data (STATUS_BAD_STACK). Keep functions whole.
    if(WIN32)
        target_compile_options(rp2atu_core_opt PRIVATE -fno-reorder-blocks-and-partition)
    endif()
    set_target_properties(rp2atu_core_opt PROPERTIES C_EXTENSIONS OFF)

    add_executable(unit_tests_opt ${UNIT_TEST_SOURCES} ${UNIT_TEST_EXTRA_SOURCES})
    target_include_directories(unit_tests_opt PRIVATE test/unit)
    target_link_libraries(unit_tests_opt rp2atu_core_opt unity)
    target_compile_options(unit_tests_opt PRIVATE -Wall -Wextra)
    add_test(NAME unit_tests_opt COMMAND unit_tests_opt)

    # The closed-form shifts/rotates (cpu_alu.c, -O2 core) against the former single-bit loop (test/unit/shift_ref.h).
    add_executable(shift_check test/host/shift_check.c)
    target_include_directories(shift_check PRIVATE test/unit)
    target_link_libraries(shift_check rp2atu_core_opt)
    target_compile_options(shift_check PRIVATE -Wall -Wextra -Werror -O2)
    add_test(NAME shift_exhaustive COMMAND shift_check)
    set_tests_properties(shift_exhaustive PROPERTIES TIMEOUT 60)

    # U3 Task 3a: power cuts at random NOR operations against the C: store (hdd_nor) on the simulated NOR (sim_nor),
    # strict per-home oracle, cuts during the recovery too. Long runs: hdd_powercut --cuts N --seed S.
    add_executable(hdd_powercut test/host/hdd_powercut.c test/host/hdd_powercut_cache.c)
    target_link_libraries(hdd_powercut rp2atu_core_opt)
    target_compile_options(hdd_powercut PRIVATE -Wall -Wextra -Werror -O2)
    add_test(NAME hdd_powercut COMMAND hdd_powercut --cuts 5000 --seed 1)
    set_tests_properties(hdd_powercut PROPERTIES TIMEOUT 60)
    # U3 Task 3b: the stage through the C: cache (hdd_cache): guest sector writes/reads, ticks, victims, power cuts;
    # per-sector oracle. Long runs: hdd_powercut --cache --cuts N --seed S; measurement: hdd_powercut --measure [--max].
    add_test(NAME hdd_powercut_cache COMMAND hdd_powercut --cache --cuts 1000 --seed 1)
    set_tests_properties(hdd_powercut_cache PROPERTIES TIMEOUT 60)
    # U5 Task 2: the same two stages on drive B: (store layout "Floppy 720K", 768 KB, synchronous erase as the program
    # flash adapter). Long runs: hdd_powercut [--cache] --layout b720 --cuts N --seed S.
    add_test(NAME hdd_powercut_b COMMAND hdd_powercut --layout b720 --cuts 2000 --seed 1)
    set_tests_properties(hdd_powercut_b PROPERTIES TIMEOUT 60)
    add_test(NAME hdd_powercut_cache_b COMMAND hdd_powercut --cache --layout b720 --cuts 1000 --seed 1)
    set_tests_properties(hdd_powercut_cache_b PROPERTIES TIMEOUT 60)

    # Host runner: the AT machine with its screen as a VT stream (stdout / TCP). Windows console API and Winsock.
    add_executable(rp2atu_host test/host/rp2atu_host.c test/host/host_term.c)
    target_include_directories(rp2atu_host PRIVATE test/host)
    target_link_libraries(rp2atu_host rp2atu_core_opt)
    if(WIN32)
        target_link_libraries(rp2atu_host ws2_32 winmm)
    endif()
    target_compile_options(rp2atu_host PRIVATE -Wall -Wextra -Werror -O2)

    # Runner ctests: boot sector programs as 1.44 MB images (tools/mktestprogs.py --image) in the build dir;
    # cmake/run_host_case.cmake runs the runner and checks exit code and output ("|" separates list items).
    set(HOST_CASE_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_host_case.cmake)
    set(HOST_IMAGES)
    foreach(prog e9_exit boot_ok kbflags)
        set(img "${CMAKE_CURRENT_BINARY_DIR}/${prog}.img")
        add_custom_command(
            OUTPUT ${img}
            COMMAND ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/mktestprogs.py --image ${prog} ${img}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/mktestprogs.py ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkbios.py
            COMMENT "Writing the ${prog} test floppy (tools/mktestprogs.py --image)")
        list(APPEND HOST_IMAGES ${img})
    endforeach()
    add_custom_target(rp2atu_host_images ALL DEPENDS ${HOST_IMAGES})
    # headless = cycle mode, E9h text on stdout, "[exit 3]" ends the runner with 3
    add_test(NAME host_e9_exit COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/e9_exit.img|--max-seconds|30" -DEXPECT_EXIT=3
        "-DEXPECT=hello|[exit 3]" -P ${HOST_CASE_SCRIPT})
    # no floppy: no "[exit N]" -> "[timeout]", 124
    add_test(NAME host_timeout COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--max-seconds|2" -DEXPECT_EXIT=124 "-DEXPECT=[timeout]" -P ${HOST_CASE_SCRIPT})
    # boot_ok.img writes "BOOT OK" into the text buffer; the snapshot after 2 s guest time shows it
    add_test(NAME host_boot_ok COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--dump-text-at|2000" -DEXPECT_EXIT=0
        "-DEXPECT=BOOT OK" -P ${HOST_CASE_SCRIPT})
    # kbflags.img: NumLock is on at the start (BIOS default), then "[exit 0]"
    add_test(NAME host_numlock COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/kbflags.img|--max-seconds|30" -DEXPECT_EXIT=0
        "-DEXPECT=numlock on<CR><LF>[exit 0]" -P ${HOST_CASE_SCRIPT})
    # the screen snapshot as UTF-8 text: the box "System Configuration" (U2) with the runner's fake board info
    add_test(NAME vt_snapshot COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--dump-text-at|3000" -DEXPECT_EXIT=0
        "-DEXPECT=RP2AT-UART System Configuration|Processor     : 80286|Ext. Memory   : 6144 KB|Display       : CGA (text only)|Floppy A:     : None|Hard Disk C:  : none (no NOR)|Boot Order    : C:, A: (no C:)|QSPI Speed    : Normal|NOR Flash     : not found|Boot failed"
        -P ${HOST_CASE_SCRIPT})

    # U3 task 2: the NOR row and the notes under the box from --nor-id (the policy's decision for that ID)
    add_test(NAME host_nor_box_supported COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--nor-id|EF4018|--dump-text-at|3000" -DEXPECT_EXIT=0
        "-DEXPECT=NOR Flash     : W25Q128 16 MB QPI|Boot failed" "-DREJECT=not supported|not found"
        -P ${HOST_CASE_SCRIPT})
    add_test(NAME host_nor_box_unsupported COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--nor-id|EF4019|--dump-text-at|3000" -DEXPECT_EXIT=0
        "-DEXPECT=NOR Flash     : not supported|NOR: not supported (EF 40 19)|Boot failed" "-DREJECT=W25Q128"
        -P ${HOST_CASE_SCRIPT})
    add_test(NAME host_nor_box_absent COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--nor-id|000000|--dump-text-at|3000" -DEXPECT_EXIT=0
        "-DEXPECT=NOR Flash     : not found|Boot failed" "-DREJECT=NOR: not supported"
        -P ${HOST_CASE_SCRIPT})

    # U2 task 3: the POST window (forced on headless), the setup page and the --settings file. Keys come as terminal
    # bytes (--keys-at, {NAME} = the PuTTY sequence of that key: {DEL} = ESC [3~, {F2} = ESC [12~, ...; no "[" in ARGS -
    # run_host_case.cmake's lists cannot hold one).
    set(HEXFILE ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/hexfile.py)
    string(REPLACE ";" "|" HEXFILE_ARGS "${HEXFILE}")
    add_test(NAME host_post_window_hint COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--post-window|on|--dump-text-at|500" -DEXPECT_EXIT=0
        "-DEXPECT=RP2AT-UART BIOS ${RP2ATU_VERSION}|Press DEL or F2 for Setup" "-DREJECT=System Configuration" -P ${HOST_CASE_SCRIPT})
    # F2 opens the page (defaults shown)
    add_test(NAME host_setup_f2 COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--post-window|on|--keys-at|300|{F2}|--dump-text-at|800" -DEXPECT_EXIT=0
        "-DEXPECT=RP2AT-UART BIOS Setup|Boot Order|[C:, A:        ]|Hard Disk C:|Speaker LED|Load Defaults|F10 Save & Restart"
        "-DREJECT=Erase C:"
        -P ${HOST_CASE_SCRIPT})
    # DEL, Boot Order stays C:, A: (the default since U3 task 4), down twice, Speaker LED Right (Off), F10: the 14-byte
    # block in the file, the restart; kbflags.img then reports NumLock on (always on, the old field is a reserved byte)
    set(SETUP_FILE ${CMAKE_CURRENT_BINARY_DIR}/host_setup_save.bin)
    add_test(NAME host_setup_save COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${SETUP_FILE}"
        "-DARGS=--headless|--post-window|on|--settings|${SETUP_FILE}|--floppy|${CMAKE_CURRENT_BINARY_DIR}/kbflags.img|--keys-at|300|{DEL}|--keys-at|600|{DOWN}{DOWN}{RIGHT}|--keys-at|900|{F10}|--max-seconds|30"
        -DEXPECT_EXIT=0 "-DEXPECT=[setup] saved, restarting|numlock on<CR><LF>[exit 0]"
        "-DPOST_CHECK=${HEXFILE_ARGS}|check|${SETUP_FILE}|52324155010401000001a2f0113b" -P ${HOST_CASE_SCRIPT})
    # without --settings: F10 stores nothing, but the restart applies the new Boot Order (box after the restart)
    add_test(NAME host_setup_box_after_save COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--keys-at|300|{DEL}|--keys-at|600|{LEFT}|--keys-at|900|{F10}|--dump-text-at|5000"
        -DEXPECT_EXIT=0 "-DEXPECT=Boot Order    : A:, C: (no C:)|Floppy A:     : 1440 KB (file)|BOOT OK"
        -P ${HOST_CASE_SCRIPT})
    # Esc discards the change and boots at once (NumLock stays on, the file is not written)
    set(SETUP_ESC_FILE ${CMAKE_CURRENT_BINARY_DIR}/host_setup_esc.bin)
    add_test(NAME host_setup_esc COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${SETUP_ESC_FILE}"
        "-DARGS=--headless|--post-window|on|--settings|${SETUP_ESC_FILE}|--floppy|${CMAKE_CURRENT_BINARY_DIR}/kbflags.img|--keys-at|300|{DEL}|--keys-at|600|{DOWN}{DOWN}{RIGHT}|--keys-at|900|{ESC}|--max-seconds|30"
        -DEXPECT_EXIT=0 "-DEXPECT=[setup] discarded|numlock on<CR><LF>[exit 0]" "-DREJECT=restarting"
        "-DPOST_CHECK=${HEXFILE_ARGS}|absent|${SETUP_ESC_FILE}" -P ${HOST_CASE_SCRIPT})
    # a stored block is applied at the start (Boot Order A:, C: - a stored value stays although the default is C:, A:
    # since U3 task 4 - shown in the box), no window needed; a stale NumLock byte of an older block is ignored (the byte
    # stays reserved)
    # U4 remote work: {SETUP} = Ctrl+] s - the reset opens the setup page without DEL/F2 (one-shot); Esc there boots
    add_test(NAME host_setup_restart COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--keys-at|3000|{SETUP}|--dump-text-at|r1+500"
        -DEXPECT_EXIT=0 "-DEXPECT=RP2AT-UART BIOS Setup|Boot Order|F10 Save & Restart"
        "-DREJECT=Press DEL or F2 for Setup|BOOT OK" -P ${HOST_CASE_SCRIPT})
    add_test(NAME host_setup_restart_esc COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--keys-at|3000|{SETUP}|--keys-at|r1+500|{ESC}|--dump-text-at|r1+3000"
        -DEXPECT_EXIT=0 "-DEXPECT=[setup] discarded|BOOT OK" "-DREJECT=RP2AT-UART BIOS Setup" -P ${HOST_CASE_SCRIPT})
    set(SETUP_LOAD_FILE ${CMAKE_CURRENT_BINARY_DIR}/host_settings_load.bin)
    add_test(NAME host_settings_load COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${HEXFILE_ARGS}|write|${SETUP_LOAD_FILE}|523241550104000001001096b1ed"
        "-DARGS=--headless|--settings|${SETUP_LOAD_FILE}|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--dump-text-at|3000"
        -DEXPECT_EXIT=0 "-DEXPECT=Boot Order    : A:, C: (no C:)|BOOT OK" -P ${HOST_CASE_SCRIPT})

    # U3 task 4: C: in a simulated NOR (--hdd <file>, sim_nor; images only in the build dir, never committed). A blank chip
    # (missing file) and one with foreign content (no C: header) are an empty C: (00h, box "(empty)"): the default
    # order C:, A: falls back to A:, and nothing is written - the file is unchanged after the run.
    set(HDD_BLANK_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_blank.nor)
    add_test(NAME hdd_boot_fallback COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${HDD_BLANK_NOR}"
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--hdd|${HDD_BLANK_NOR}|--dump-text-at|3000"
        -DEXPECT_EXIT=0
        "-DEXPECT=Hard Disk C:  : 15.75 MB (empty)|Boot Order    : C:, A:|NOR Flash     : W25Q128 16 MB QPI|Booting from C:<LF>No boot sector on C:<LF>BOOT OK from A:"
        "-DREJECT=(no C:)" "-DPOST_CHECK=${HEXFILE_ARGS}|norcheck|${HDD_BLANK_NOR}|16|blank" -P ${HOST_CASE_SCRIPT})
    set(HDD_FOREIGN_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_foreign.nor)
    add_test(NAME hdd_boot_fallback_foreign COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${HEXFILE_ARGS}|norfill|${HDD_FOREIGN_NOR}|8|foreign"
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--hdd|${HDD_FOREIGN_NOR}|--nor-size|8|--dump-text-at|3000"
        -DEXPECT_EXIT=0
        "-DEXPECT=Hard Disk C:  : 7.88 MB (empty)|NOR Flash     : W25Q64 8 MB QPI|No boot sector on C:<LF>BOOT OK from A:"
        "-DPOST_CHECK=${HEXFILE_ARGS}|norcheck|${HDD_FOREIGN_NOR}|8|foreign" -P ${HOST_CASE_SCRIPT})
    # setup "Erase C: (whole NOR)" on a 4 MB chip with foreign content: Up (wraps to the entry), Enter, Y - the
    # erase runs as store steps in the main loop; F10 restarts: C: is now a formatted, fully erased 3.75 MB disk (FFh:
    # no boot sector); the file holds the header and an erased data area
    set(HDD_ERASE_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_erase.nor)
    add_test(NAME hdd_setup_erase COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${HEXFILE_ARGS}|norfill|${HDD_ERASE_NOR}|4|foreign"
        "-DARGS=--headless|--post-window|on|--hdd|${HDD_ERASE_NOR}|--nor-size|4|--keys-at|300|{DEL}|--keys-at|600|{UP}|--keys-at|800|{ENTER}|--keys-at|1000|y|--keys-at|2500|{F10}|--dump-text-at|6000"
        -DEXPECT_EXIT=0
        "-DEXPECT=[setup] erasing C:<CR><LF>[setup] C: erased<CR><LF>[setup] unchanged, restarting|Hard Disk C:  : 3.75 MB  |No boot sector on C:|Boot failed"
        "-DREJECT=(empty)|erase failed" "-DPOST_CHECK=${HEXFILE_ARGS}|norerased|${HDD_ERASE_NOR}|4"
        -P ${HOST_CASE_SCRIPT})
    # ... a power cut during that erase (the 10th NOR operation after the Y): the store opens as "erase interrupted"
    # (EA_PENDING: a read-only empty C:) with the note under the box
    set(HDD_ERASE_CUT_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_erase_cut.nor)
    add_test(NAME hdd_setup_erase_cut COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DPRE_COMMAND=${HEXFILE_ARGS}|norfill|${HDD_ERASE_CUT_NOR}|4|foreign"
        "-DARGS=--headless|--post-window|on|--hdd|${HDD_ERASE_CUT_NOR}|--nor-size|4|--keys-at|300|{DEL}|--keys-at|600|{UP}|--keys-at|800|{ENTER}|--keys-at|1000|y|--hdd-cut-from|1000|--hdd-cut-after|10|--dump-text-at|6000"
        -DEXPECT_EXIT=75 "-DEXPECT=[setup] erasing C:|[hdd] power cut after 10 ops" -P ${HOST_CASE_SCRIPT})
    add_test(NAME hdd_setup_erase_cut_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
        "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--hdd|${HDD_ERASE_CUT_NOR}|--nor-size|4|--dump-text-at|3000"
        -DEXPECT_EXIT=0
        "-DEXPECT=Hard Disk C:  : erase interrupted|C: erase interrupted - use Setup, Erase C:|BOOT OK"
        -P ${HOST_CASE_SCRIPT})
    set_tests_properties(hdd_setup_erase_cut PROPERTIES FIXTURES_SETUP hdd_erase_cut)
    set_tests_properties(hdd_setup_erase_cut_check PROPERTIES FIXTURES_REQUIRED hdd_erase_cut)

    # DOS test programs: PCTEST.COM (test/dos/pctest.S: CPU, BDA, PIT, PIC, KBD, CMOS, A20, BIOS, INT 15h for
    # the text AT) and CPUBENCH.COM, assembled with the binutils of the host GCC (GNU as --32, .code16), linked at 100h
    # and copied out as a flat binary. PE linker on Windows (w64devkit), ELF elsewhere. Only .text is copied:
    # cmake/pctest_sections.cmake stops the build if the object has data in another section.
    get_filename_component(rp2atu_host_bin ${CMAKE_C_COMPILER} DIRECTORY)
    find_program(RP2ATU_AS NAMES as HINTS ${rp2atu_host_bin} REQUIRED)
    if(WIN32)
        set(dos_ld_args -m i386pe --image-base 0 --section-alignment 16 --file-alignment 16)
    else()
        set(dos_ld_args -m elf_i386)
    endif()
    function(rp2atu_dos_binary target src out org)
        get_filename_component(dir ${out} DIRECTORY)
        get_filename_component(stem ${src} NAME_WE)
        add_custom_command(
            OUTPUT ${out}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${dir}
            COMMAND ${RP2ATU_AS} --32 -I ${CMAKE_CURRENT_SOURCE_DIR}/test/dos -o ${dir}/${stem}.o ${src}
            COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} -DOBJ=${dir}/${stem}.o
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/pctest_sections.cmake
            COMMAND ${CMAKE_LINKER} ${dos_ld_args} -Ttext ${org} -e _start -o ${dir}/${stem}.out ${dir}/${stem}.o
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .text ${dir}/${stem}.out ${out}
            DEPENDS ${src} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/pctest_sections.cmake
            COMMENT "Assembling ${src}")
        add_custom_target(${target} ALL DEPENDS ${out})
    endfunction()
    set(PCTEST_COM ${CMAKE_CURRENT_BINARY_DIR}/pctest/PCTEST.COM)
    set(CPUBENCH_COM ${CMAKE_CURRENT_BINARY_DIR}/cpubench/CPUBENCH.COM)
    rp2atu_dos_binary(pctest ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/pctest.S ${PCTEST_COM} 0x100)
    rp2atu_dos_binary(cpubench ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/cpubench.S ${CPUBENCH_COM} 0x100)
    # U6a task 2: RTCSHOW.COM, the date/time check (DOS and BIOS view, test/dos/README.md)
    set(RTCSHOW_COM ${CMAKE_CURRENT_BINARY_DIR}/rtcshow/RTCSHOW.COM)
    rp2atu_dos_binary(rtcshow ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/rtcshow.S ${RTCSHOW_COM} 0x100)
    # T task 2: KEYTEST.COM, the keyboard check (one line per key: INT 16h AH=10h, AH=12h, the character)
    set(KEYTEST_COM ${CMAKE_CURRENT_BINARY_DIR}/keytest/KEYTEST.COM)
    rp2atu_dos_binary(keytest ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/keytest.S ${KEYTEST_COM} 0x100)

    # Test floppies: tools/mktestdisk.py turns the FreeDOS 1.4 boot floppy (not in the repository, GPL - the images
    # are build products only, never committed) into a 720 KB disk (U5 task 3: the test firmware must end below the drive B: region of
    # the program flash) that boots as fast as possible (--fast-kernel: no F5/F8 prompt;
    # FDCONFIG.SYS without SWITCHES line, AUTOEXEC.BAT with the --run lines only). testdisk.img runs "CPUBENCH /E9" and
    # "PCTEST /E9"; testdisk_wrong.img runs "PCTEST /E9 /EXPECTFAIL" (BDA.3 inverted: exactly one FAIL) - the counter-check
    # that a silent runner or a PCTEST that never fails cannot pass; boot_time.img runs only the first PCTEST lines and
    # serves ctest testdisk_boot_time. Without the original (RP2ATU_FREEDOS_BOOT, cmake/bootdisk.cmake) the ctests are
    # SKIP (77); the check is made at configure time, so re-run cmake after fetching it (tools/fetch_third_party.py).
    set(TESTDISK_IMG "${CMAKE_CURRENT_BINARY_DIR}/testdisk.img")
    set(TESTDISK_WRONG_IMG "${CMAKE_CURRENT_BINARY_DIR}/testdisk_wrong.img")
    set(BOOT_TIME_IMG "${CMAKE_CURRENT_BINARY_DIR}/boot_time.img")
    set(MKTESTDISK ${CMAKE_CURRENT_SOURCE_DIR}/tools/mktestdisk.py)
    set(MKTESTDISK_DEPS ${MKTESTDISK} ${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py
                        ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkfloppy.py ${PCTEST_COM} ${CPUBENCH_COM})
    set(TESTDISK_TESTS testdisk_boot testdisk_wrong testdisk_boot_time)
    if(EXISTS "${RP2ATU_FREEDOS_BOOT}")
        add_custom_command(
            OUTPUT ${TESTDISK_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${TESTDISK_IMG} --fast-kernel
                    --run "CPUBENCH /E9" --run "PCTEST /E9" --add ${PCTEST_COM} ${CPUBENCH_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT}
            COMMENT "Writing the test floppy testdisk.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_command(
            OUTPUT ${TESTDISK_WRONG_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${TESTDISK_WRONG_IMG} --fast-kernel
                    --run "CPUBENCH /E9" --run "PCTEST /E9 /EXPECTFAIL" --add ${PCTEST_COM} ${CPUBENCH_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT}
            COMMENT "Writing the counter-check floppy testdisk_wrong.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_command(
            OUTPUT ${BOOT_TIME_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${BOOT_TIME_IMG} --fast-kernel
                    --run "PCTEST /E9 /G:CPU" --add ${PCTEST_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT}
            COMMENT "Writing the boot time floppy boot_time.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_target(testdisk ALL DEPENDS ${TESTDISK_IMG} ${TESTDISK_WRONG_IMG} ${BOOT_TIME_IMG})
        # every check passes: exit 0, the closing line, and the first and the last check really ran
        add_test(NAME testdisk_boot COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${TESTDISK_IMG}|--max-seconds|120" -DEXPECT_EXIT=0
            "-DEXPECT=PCTEST - RP2AT-UART (AT, CGA text)|CPUBENCH |PASS CPU.1 |PASS BDA.2 |PASS BIOS.1 |PASS I15.1 |PASS I15.9 |PCTEST DONE FAIL=0<CR><LF>[exit 0]"
            "-DREJECT=<LF>FAIL " -P ${HOST_CASE_SCRIPT})
        # counter-check: exactly the inverted BDA.3 fails -> exit 1 and that FAIL line
        add_test(NAME testdisk_wrong COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${TESTDISK_WRONG_IMG}|--max-seconds|120" -DEXPECT_EXIT=1
            "-DEXPECT=CPUBENCH |/EXPECTFAIL: BDA.3 inverted|<LF>FAIL BDA.3 |PASS I15.9 |PCTEST DONE FAIL=1<CR><LF>[exit 1]"
            -P ${HOST_CASE_SCRIPT})
        # guest time from the reset to the first E9h byte of the first --run program (no limit, only printed)
        add_test(NAME testdisk_boot_time COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--report-boot|--floppy|${BOOT_TIME_IMG}|--max-seconds|120" -DEXPECT_EXIT=0
            "-DEXPECT=[boot] | ms guest<LF>|[exit 0]" -P ${HOST_CASE_SCRIPT})
    else()
        foreach(name ${TESTDISK_TESTS})
            add_test(NAME ${name} COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT}
                     ${CMAKE_CURRENT_BINARY_DIR}/${name}_skip.img)
        endforeach()
    endif()
    set_tests_properties(${TESTDISK_TESTS} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    # U6a task 2: the battery clock on the host - rp2atu_host --rtc <file> = a simulated
    # DS3231 (19 hex registers; the simulated clock STANDS), --rtc-read-only = the test firmware's mode. RTCSHOW /E9
    # writes what DOS (INT 21h) and the BIOS (INT 1Ah) think the time is; DATE and TIME are typed with --keys-at
    # (FreeCOM takes them as arguments); the file is checked with tools/rtcfile.py (POST_CHECK). rtc.img runs "RTCSHOW
    # /E9" at the boot, rtc_x.img "RTCSHOW /E9 /X" (ends the run). The end of a run prints "RP2ATU: rtc stats ..." (the
    # counters of rtclock). rtc_preset.txt = 2026-11-20 14:03:05, OSF clear, 25 C.
    #   rtc_set     the file sets the CMOS clock at the start; DATE/TIME typed in DOS go back to the chip and the file
    #   rtc_again   the next start reads that time (2030-12-24 08:15:0x)
    #   rtc_none    no --rtc: CMOS 1990-01-01, box "None", no note, no start line
    #   rtc_osf     a new chip (no file, OSF set): 1990-01-01, start line "invalid (OSF)"; DATE makes it valid
    #   rtc_box_ok / rtc_box_invalid   the box row (dump of the screen) and the note under the box
    #   rtc_freedos_keep  the FreeDOS kernel's own set at the boot (INT 1Ah AH=03h and 05h, < 2 s from the standing chip)
    #                     is not written: unchanged=2, the file as it was. Margin: the kernel writes
    #                     back the time it read at its start plus the guest time until its set, here about 1 s after
    #                     the standing chip (:05 -> :06); the 2 s rule (RTCLOCK_KEEP_SECONDS, src/core/rtclock.c
    #                     chip_close_to) keeps it only for |d| < 2 s. Shifting the preset does not help (the gap is
    #                     relative). If a later change of the boot (FreeDOS config, cycle accounting, POST window)
    #                     makes this red with "writes=1 unchanged=1": measure the kernel's set (RTCSHOW line) - a gap
    #                     of 2 s is a boot-timing change, not an rtclock bug (the board's chip runs on)
    #   rtc_read_only     --rtc-read-only: DOS takes DATE, the file stays as it was (suppressed >= 1, writes = 0)
    #   rtc_pctest  the whole PCTEST with the clock: PCTEST writes nothing to the chip; the kernel does at the boot, so
    #               rtc_pctest_check compares every register but the seconds with the preset
    set(RTC_IMG "${CMAKE_CURRENT_BINARY_DIR}/rtc.img")
    set(RTC_X_IMG "${CMAKE_CURRENT_BINARY_DIR}/rtc_x.img")
    set(RTC_T1 5000)
    set(RTC_T2 6000)
    set(RTC_T3 7000)
    set(RTC_T4 8000)
    set(RTC_TESTS rtc_set rtc_again rtc_none rtc_osf rtc_box_ok rtc_box_invalid rtc_freedos_keep rtc_read_only rtc_pctest
                  rtc_pctest_check)
    if(EXISTS "${RP2ATU_FREEDOS_BOOT}")
        add_custom_command(
            OUTPUT ${RTC_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${RTC_IMG} --fast-kernel
                    --run "RTCSHOW /E9" --add ${RTCSHOW_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT} ${RTCSHOW_COM}
            COMMENT "Writing the clock floppy rtc.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_command(
            OUTPUT ${RTC_X_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${RTC_X_IMG} --fast-kernel
                    --run "RTCSHOW /E9 /X" --add ${RTCSHOW_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT} ${RTCSHOW_COM}
            COMMENT "Writing the clock floppy rtc_x.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_target(rtc_images ALL DEPENDS ${RTC_IMG} ${RTC_X_IMG})
        set(RTC_PRESET "${CMAKE_CURRENT_BINARY_DIR}/rtc_preset.txt")
        file(CONFIGURE OUTPUT ${RTC_PRESET} CONTENT "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00\n"
             NEWLINE_STYLE UNIX)
        set(RTC_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_set.txt")
        set(RTC_NEW_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_new.txt")
        set(RTC_KEEP_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_keep.txt")
        set(RTC_RO_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_ro.txt")
        set(RTC_BOX_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_box.txt")
        set(RTC_PCTEST_FILE "${CMAKE_CURRENT_BINARY_DIR}/rtc_pctest.txt")
        set(RTCFILE ${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/rtcfile.py)
        # typed at A:\> (the boot with RTCSHOW /E9 is done after about 3 s guest time)
        set(RTC_KEYS_SET "--keys-at|${RTC_T1}|date 12-24-2030\\r|--keys-at|${RTC_T2}|time 08:15:00\\r|--keys-at|${RTC_T3}|rtcshow /e9\\r|--keys-at|${RTC_T4}|rtcshow /x\\r")
        add_test(NAME rtc_set_setup COMMAND ${CMAKE_COMMAND} -E copy ${RTC_PRESET} ${RTC_FILE})
        add_test(NAME rtc_set COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--rtc|${RTC_FILE}|${RTC_KEYS_SET}|--max-seconds|60" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 2026-11-20 14:03:05 (25 C)|RTCSHOW DOS 2026-11-20 14:03:|BIOS 2026-11-20 14:03:|RTCSHOW DOS 2030-12-24 08:15:|BIOS 2030-12-24 08:15:|[exit 0]"
            "-DREJECT=BIOS error|Invalid"
            "-DPOST_CHECK=${RTCFILE}|time|${RTC_FILE}|2030-12-24|08:15|10" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_again COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_X_IMG}|--rtc|${RTC_FILE}|--max-seconds|60" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 2030-12-24 08:15:0|RTCSHOW DOS 2030-12-24 08:15:|BIOS 2030-12-24 08:15:|[exit 0]"
            "-DREJECT=BIOS error" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_none COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--dump-text-at|${RTC_T1}" -DEXPECT_EXIT=0
            "-DEXPECT=RTCSHOW DOS 1990-01-01 00:00:|BIOS 1990-01-01 00:00:|RTC           : None"
            "-DREJECT=RP2ATU: RTC|RTC: time invalid|BIOS error|invalid" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_osf_setup COMMAND ${CMAKE_COMMAND} -E rm -f ${RTC_NEW_FILE})
        add_test(NAME rtc_osf COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--rtc|${RTC_NEW_FILE}|--keys-at|${RTC_T1}|date 01-02-2031\\r|--keys-at|${RTC_T2}|time 00:00:00\\r|--keys-at|${RTC_T3}|rtcshow /e9\\r|--keys-at|${RTC_T4}|rtcshow /x\\r|--max-seconds|60" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 time invalid (OSF)|RTCSHOW DOS 1990-01-01 00:00:|BIOS 1990-01-01 00:00:|RTCSHOW DOS 2031-01-02 00:00:|[exit 0]"
            "-DREJECT=BIOS error|Invalid"
            "-DPOST_CHECK=${RTCFILE}|time|${RTC_NEW_FILE}|2031-01-02|00:00|10" "-DPOST_CHECK2=${RTCFILE}|osf|${RTC_NEW_FILE}|clear"
            -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_box_ok_setup COMMAND ${CMAKE_COMMAND} -E copy ${RTC_PRESET} ${RTC_BOX_FILE})
        add_test(NAME rtc_box_ok COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--rtc|${RTC_BOX_FILE}|--rtc-read-only|--dump-text-at|${RTC_T1}" -DEXPECT_EXIT=0
            "-DEXPECT=RTC           : DS3231 |Booting from A:"
            "-DREJECT=RTC: time invalid|DS3231 invalid" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_box_invalid COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--rtc|${CMAKE_CURRENT_BINARY_DIR}/rtc_box_missing.txt|--rtc-read-only|--dump-text-at|${RTC_T1}" -DEXPECT_EXIT=0
            "-DEXPECT=RTC           : DS3231 invalid|RTC: time invalid - set it with DATE and TIME|Booting from A:" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_freedos_keep_setup COMMAND ${CMAKE_COMMAND} -E copy ${RTC_PRESET} ${RTC_KEEP_FILE})
        add_test(NAME rtc_freedos_keep COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_X_IMG}|--rtc|${RTC_KEEP_FILE}|--max-seconds|60" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 2026-11-20 14:03:05 (25 C)|RTCSHOW DOS 2026-11-20 14:03:|writes=0 unchanged=2 suppressed=0 rejected=0 dropped=0"
            "-DPOST_CHECK=${RTCFILE}|same|${RTC_KEEP_FILE}|${RTC_PRESET}" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_read_only_setup COMMAND ${CMAKE_COMMAND} -E copy ${RTC_PRESET} ${RTC_RO_FILE})
        add_test(NAME rtc_read_only COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${RTC_IMG}|--rtc|${RTC_RO_FILE}|--rtc-read-only|${RTC_KEYS_SET}|--max-seconds|60" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 2026-11-20 14:03:05 (25 C)|RTCSHOW DOS 2030-12-24 08:15:|BIOS 2030-12-24 08:15:|writes=0 unchanged=0 suppressed=|[exit 0]"
            "-DPOST_CHECK=${RTCFILE}|same|${RTC_RO_FILE}|${RTC_PRESET}" -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_pctest_setup COMMAND ${CMAKE_COMMAND} -E copy ${RTC_PRESET} ${RTC_PCTEST_FILE})
        add_test(NAME rtc_pctest COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${TESTDISK_IMG}|--rtc|${RTC_PCTEST_FILE}|--max-seconds|180" -DEXPECT_EXIT=0
            "-DEXPECT=RP2ATU: RTC DS3231 2026-11-20 14:03:05 (25 C)|PASS CMOS.5 |PASS BIOS.8 |PCTEST DONE FAIL=0<CR><LF>"
            "-DREJECT=<LF>FAIL " -P ${HOST_CASE_SCRIPT})
        add_test(NAME rtc_pctest_check COMMAND ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/rtcfile.py same
                 ${RTC_PCTEST_FILE} ${RTC_PRESET} --no-seconds)
        set_tests_properties(rtc_set_setup PROPERTIES FIXTURES_SETUP rtc_file_new)
        set_tests_properties(rtc_set PROPERTIES FIXTURES_REQUIRED rtc_file_new FIXTURES_SETUP rtc_file_set)
        set_tests_properties(rtc_again PROPERTIES FIXTURES_REQUIRED rtc_file_set)
        set_tests_properties(rtc_osf_setup PROPERTIES FIXTURES_SETUP rtc_osf_new)
        set_tests_properties(rtc_osf PROPERTIES FIXTURES_REQUIRED rtc_osf_new)
        set_tests_properties(rtc_box_ok_setup PROPERTIES FIXTURES_SETUP rtc_box_new)
        set_tests_properties(rtc_box_ok PROPERTIES FIXTURES_REQUIRED rtc_box_new)
        set_tests_properties(rtc_freedos_keep_setup PROPERTIES FIXTURES_SETUP rtc_keep_new)
        set_tests_properties(rtc_freedos_keep PROPERTIES FIXTURES_REQUIRED rtc_keep_new)
        set_tests_properties(rtc_read_only_setup PROPERTIES FIXTURES_SETUP rtc_ro_new)
        set_tests_properties(rtc_read_only PROPERTIES FIXTURES_REQUIRED rtc_ro_new)
        set_tests_properties(rtc_pctest_setup PROPERTIES FIXTURES_SETUP rtc_pctest_new)
        set_tests_properties(rtc_pctest PROPERTIES FIXTURES_REQUIRED rtc_pctest_new FIXTURES_SETUP rtc_pctest_ran)
        set_tests_properties(rtc_pctest_check PROPERTIES FIXTURES_REQUIRED rtc_pctest_ran)
    else()
        foreach(name ${RTC_TESTS})
            add_test(NAME ${name} COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT}
                     ${CMAKE_CURRENT_BINARY_DIR}/${name}_skip.img)
        endforeach()
    endif()
    set_tests_properties(${RTC_TESTS} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

    # T task 2: keyboard matrix on the host. keytest.img runs "KEYTEST /E9 /Q /X" at the boot (one line per key to port E9h,
    # "[exit 0]" after Esc Esc); the keys are typed with --keys-at from 5 s guest time on (the boot is done after about
    # 3 s) and checked against the BIOS codes (IBM table) and the shift status at the moment the key was fetched.
    set(KEYTEST_IMG "${CMAKE_CURRENT_BINARY_DIR}/keytest.img")
    if(EXISTS "${RP2ATU_FREEDOS_BOOT}")
        add_custom_command(
            OUTPUT ${KEYTEST_IMG}
            COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT} ${KEYTEST_IMG} --fast-kernel
                    --run "KEYTEST /E9 /Q /X" --add ${KEYTEST_COM}
            DEPENDS ${MKTESTDISK_DEPS} ${RP2ATU_FREEDOS_BOOT} ${KEYTEST_COM}
            COMMENT "Writing the keyboard floppy keytest.img (tools/mktestdisk.py)"
            VERBATIM)
        add_custom_target(keytest_image ALL DEPENDS ${KEYTEST_IMG})
        # key table: <name>:<AX plain>:<AX Shift>:<AX Ctrl>:<AX Alt> (INT 16h AH=10h; IBM table of the enhanced keyboard,
        # gray keys with E0h as the character)
        set(KEYTEST_NAV UP:48E0:48E0:8DE0:9800 DOWN:50E0:50E0:91E0:A000 LEFT:4BE0:4BE0:73E0:9B00 RIGHT:4DE0:4DE0:74E0:9D00
            HOME:47E0:47E0:77E0:9700 END:4FE0:4FE0:75E0:9F00 PGUP:49E0:49E0:84E0:9900 PGDN:51E0:51E0:76E0:A100
            INS:52E0:52E0:92E0:A200:00A0 DEL:53E0:53E0:93E0:A300)
        set(KEYTEST_FN F1:3B00:5400:5E00:6800 F2:3C00:5500:5F00:6900 F3:3D00:5600:6000:6A00 F4:3E00:5700:6100:6B00
            F5:3F00:5800:6200:6C00 F6:4000:5900:6300:6D00 F7:4100:5A00:6400:6E00 F8:4200:5B00:6500:6F00
            F9:4300:5C00:6600:7000 F10:4400:5D00:6700:7100 F11:8500:8700:8900:8B00 F12:8600:8800:8A00:8C00)
        # shift status (INT 16h AH=12h) at the moment the key was fetched: Num Lock (20h) + left Shift 02h / left Ctrl
        # 0124h / left Alt 0228h / Ctrl+Shift 0126h / Alt+Shift 022Ah
        set(KEYTEST_ST_NONE 0020)
        set(KEYTEST_ST_SHIFT 0022)
        set(KEYTEST_ST_CTRL 0124)
        set(KEYTEST_ST_ALT 0228)
        # keys_case(<ctest name> <ARGS keys part> <expected lines...>): one entry every 250 ms from 5 s on; the whole
        # output is one contiguous EXPECT item (header, the lines in this order, Esc Esc, exit line)
        set(KEYTEST_HEAD "KEYTEST - press keys, Esc Esc ends<CR><LF>")
        set(KEYTEST_TAIL "KEY 011B 0020 .<CR><LF>KEY 011B 0020 .<CR><LF>[exit 0]<CR><LF>")
        function(keytest_case name keys_args expect)
            add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
                "-DARGS=--headless|--floppy|${KEYTEST_IMG}|${keys_args}|--max-seconds|60" -DEXPECT_EXIT=0
                "-DEXPECT=${KEYTEST_HEAD}${expect}${KEYTEST_TAIL}" -P ${HOST_CASE_SCRIPT})
        endfunction()
        # from a key table: each key plain, with SHIFT+, CTRL+, ALT+ (the ctest <name>_<table>)
        function(keytest_table name table)
            set(t 5000)
            set(args "")
            set(expect "")
            foreach(row ${table})
                string(REPLACE ":" ";" f "${row}")
                list(GET f 0 key)
                list(GET f 1 ax_plain)
                list(GET f 2 ax_SHIFT)
                list(GET f 3 ax_CTRL)
                list(GET f 4 ax_ALT)
                list(LENGTH f nf)
                set(st_plain ${KEYTEST_ST_NONE})
                if(nf GREATER 5) # Ins toggles the insert state: Ins 00A0, Shift+Ins toggles it back off
                    list(GET f 5 st_plain)
                endif()
                foreach(m plain SHIFT CTRL ALT)
                    if(m STREQUAL "plain")
                        set(keyname "{${key}}")
                        set(ax ${ax_plain})
                        set(st ${st_plain})
                    else()
                        set(keyname "{${m}+${key}}")
                        set(ax ${ax_${m}})
                        set(st ${KEYTEST_ST_${m}})
                    endif()
                    string(APPEND args "--keys-at|${t}|${keyname}|")
                    string(APPEND expect "KEY ${ax} ${st} .<CR><LF>")
                    math(EXPR t "${t} + 250")
                endforeach()
            endforeach()
            string(APPEND args "--keys-at|${t}|{ESC}{ESC}")
            keytest_case(${name} "${args}" "${expect}")
        endfunction()
        keytest_table(keys_xterm_nav "${KEYTEST_NAV}")
        keytest_table(keys_xterm_fn "${KEYTEST_FN}")
        # PuTTY and xterm forms without modifier (raw bytes: ESC [ H / F, ESC O H / F / P / Q, ESC [ 1 ; 1 P), PuTTY's
        # Ctrl+arrows (ESC O A-D) and Shift+Tab (ESC [ Z), Alt+character
        set(t 5000)
        set(args "")
        set(expect "")
        function(putty_key keys ax_st)
            string(APPEND args "--keys-at|${t}|${keys}|")
            set(ch .)
            if(ARGC GREATER 2)
                set(ch ${ARGV2})
            endif()
            string(APPEND expect "KEY ${ax_st} ${ch}<CR><LF>")
            math(EXPR t "${t} + 250")
            set(args "${args}" PARENT_SCOPE)
            set(expect "${expect}" PARENT_SCOPE)
            set(t ${t} PARENT_SCOPE)
        endfunction()
        putty_key("\\e\\x5bH" "47E0 0020")
        putty_key("\\e\\x5bF" "4FE0 0020")
        putty_key("\\eOH" "47E0 0020")
        putty_key("\\eOF" "4FE0 0020")
        putty_key("\\eOP" "3B00 0020")
        putty_key("\\eOQ" "3C00 0020")
        # ctest arguments: ";" (list separator) and "[" (bracket lists) travel as \x3b / \x5b
        putty_key("\\e\\x5b1\\x3b1P" "3B00 0020")
        putty_key("\\eOA" "8DE0 0124")
        putty_key("\\eOB" "91E0 0124")
        putty_key("\\eOC" "74E0 0124")
        putty_key("\\eOD" "73E0 0124")
        putty_key("\\e\\x5bZ" "0F00 0022")
        putty_key("{ALT+a}" "1E00 0228")
        putty_key("{ALT+X}" "2D00 022A")
        putty_key("\\e\\x5bE" "4C35 0020" 5)
        string(APPEND args "--keys-at|${t}|{ESC}{ESC}")
        keytest_case(keys_putty "${args}" "${expect}")
        # autorepeat: 20 x Shift+Right in ONE entry - the Shift stays down for all of them (fast KEYTEST /Q)
        set(rep "")
        set(rep_exp "")
        foreach(i RANGE 1 20)
            string(APPEND rep "{SHIFT+RIGHT}")
            string(APPEND rep_exp "KEY 4DE0 0022 .<CR><LF>")
        endforeach()
        keytest_case(keys_xterm_repeat "--keys-at|5000|${rep}|--keys-at|8000|{ESC}{ESC}" "${rep_exp}")
        # modifier changes inside one entry: Ctrl+Shift+Right, then Shift+Right (Ctrl let go), then a plain key
        keytest_case(keys_xterm_combo
            "--keys-at|5000|{CTRL+SHIFT+RIGHT}{SHIFT+RIGHT}{RIGHT}|--keys-at|6000|{ALT+SHIFT+F1}|--keys-at|7000|{CTRL+ALT+SHIFT+UP}|--keys-at|8000|{ESC}{ESC}"
            "KEY 74E0 0126 .<CR><LF>KEY 4DE0 0022 .<CR><LF>KEY 4DE0 0020 .<CR><LF>KEY 6800 022A .<CR><LF>KEY 9800 032E .<CR><LF>")
        set_tests_properties(keys_xterm_nav keys_xterm_fn keys_putty keys_xterm_repeat keys_xterm_combo
                             PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    else()
        foreach(name keys_xterm_nav keys_xterm_fn keys_putty keys_xterm_repeat keys_xterm_combo)
            add_test(NAME ${name} COMMAND ${RP2ATU_PYTHON} ${MKTESTDISK} ${RP2ATU_FREEDOS_BOOT}
                     ${CMAKE_CURRENT_BINARY_DIR}/${name}_skip.img)
            set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
        endforeach()
    endif()
    # tools/mktestdisk.py unit tests (synthetic boot disk, no external data)
    add_test(NAME mktestdisk_py COMMAND ${RP2ATU_PYTHON} -m unittest -q test_mktestdisk
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools)

    # U2b: the boot floppy of the interactive firmware rp2atu, here as build-host/bootdisk.img for the runner ctests
    # (rule and sources: cmake/bootdisk.cmake; the firmware build makes its own copy). Without a source the target is
    # missing and the ctests are SKIP (77); checked at configure time.
    set(BOOTDISK_IMG "${CMAKE_CURRENT_BINARY_DIR}/bootdisk.img")
    set(MKBOOTDISK ${CMAKE_CURRENT_SOURCE_DIR}/tools/mkbootdisk.py)
    set(BOOTDISK_TESTS bootdisk_boot bootdisk_gwbasic klotz_start klotz_quit klotz_system klotz_drop klotz_gameover hello_bas
        basic_load_system basic_run_file basic_save_refused edit_shift_select
        hdd_guest_install hdd_cut_idle hdd_cut_idle_check hdd_cut_write hdd_cut_write_check hdd_cut_flush
        hdd_cut_flush_check bdrive_first_format bdrive_persist bdrive_persist_check bdrive_cut_write
        bdrive_cut_write_check bdrive_format bdrive_incompatible bdrive_blank_dos bdrive_incompatible_dos
        usb_b_pc_to_dos usb_b_scatter usb_b_dos_to_pc usb_c_get usb_c_put usb_c_put_boot usb_esc_confirm usb_status_page
        usb_esc_no_host
        usb_b_unmount usb_actions_b_only usb_actions_c_empty usb_actions_both usb_actions_c_off usb_b_cut_saving
        usb_b_cut_saving_check)
    if(BOOTDISK_SOURCES_OK)
        rp2atu_add_bootdisk(${BOOTDISK_IMG})
        # boots to the welcome text and the prompt (welcome after ~2.5 s, prompt after ~3.8 s guest time)
        add_test(NAME bootdisk_boot COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--dump-text-at|6000" -DEXPECT_EXIT=0
            "-DEXPECT=Floppy A:     : 720 KB (file)|Welcome to RP2AT-UART|Type GWBASIC to start BASIC, then LOAD <QT>KLOTZ<QT> and RUN|README.TXT tells more.<LF><LF>A:\\>"
            "-DREJECT=Bad command|File not found|Press F8" -P ${HOST_CASE_SCRIPT})
        # GWBASIC (GWBASIC.BAT -> A:\BASIC\GWBASIC.EXE) shows its header, SYSTEM returns to the DOS prompt
        add_test(NAME bootdisk_gwbasic COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|SYSTEM\\r|--dump-text-at|12000"
            -DEXPECT_EXIT=0 "-DEXPECT=GW-BASIC |(C) Copyright Microsoft|Bytes free<LF>Ok|SYSTEM<LF>A:\\>"
            "-DREJECT=Bad command|File not found" -P ${HOST_CASE_SCRIPT})
        # KLOTZ (test/dos/basic/KLOTZ.BAS): LOAD + RUN show the frame, title and panels (the game is ready ~17.5 s)
        set(KLOTZ_RUN "--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|LOAD <QT>KLOTZ<QT>\\r|--keys-at|12000|RUN\\r")
        add_test(NAME klotz_start COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=${KLOTZ_RUN}|--dump-text-at|20000" -DEXPECT_EXIT=0
            # frame (UTF-8 of CP437 C9h/BAh/BBh/C8h/CDh): field top right + panel top left, field left edge + empty
            # cells (FAh = middle dot), bottom left corner
            "-DEXPECT=<xE2><x95><x97>    <xE2><x95><x94>|Keys              <xE2><x95><x91> <xC2><xB7> <xC2><xB7>|<xE2><x95><x9A><xE2><x95><x90>|KLOTZ| NEXT |Score            0|Rows             0|Level            1|Esc or Q   quit"
            "-DREJECT=error|Error|Ok" -P ${HOST_CASE_SCRIPT})
        # Esc ends the game cleanly: colours, cursor and the function key line are back, BASIC answers again
        add_test(NAME klotz_quit COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=${KLOTZ_RUN}|--keys-at|20000|{ESC}|--keys-at|22000|PRINT 6*7\\r|--dump-text-at|24000" -DEXPECT_EXIT=0
            "-DEXPECT=Thanks for playing KLOTZ. Score: 0<LF>Ok|PRINT 6*7<LF> 42<LF>Ok|1LIST"
            "-DREJECT=error|Error" -P ${HOST_CASE_SCRIPT})
        # ... and SYSTEM afterwards returns to DOS (GW-BASIC resets the screen, so only the prompt is left). After a
        # LOAD the FreeDOS FCB close rewrites the unchanged directory sector - accepted by blockdev_mem since U2b,
        # before that "Disk write protected" and a hanging SYSTEM.
        add_test(NAME klotz_system COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=${KLOTZ_RUN}|--keys-at|20000|{ESC}|--keys-at|22000|SYSTEM\\r|--dump-text-at|25000" -DEXPECT_EXIT=0
            "-DEXPECT=A:\\>" "-DREJECT=error|Error|protected|Abort" -P ${HOST_CASE_SCRIPT})
        # LOAD from the read-only A: no longer reports "Disk write protected"; SYSTEM returns to A:\\>
        add_test(NAME basic_load_system COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|LOAD <QT>KLOTZ<QT>\\r|--keys-at|14000|SYSTEM\\r|--dump-text-at|17000"
            -DEXPECT_EXIT=0 "-DEXPECT=LOAD <QT>KLOTZ<QT><LF>Ok|SYSTEM<LF>A:\\>"
            "-DREJECT=protected|error|Error" -P ${HOST_CASE_SCRIPT})
        # RUN "name" loads and starts in one go; TIMER works (GWBASICA.EXE)
        add_test(NAME basic_run_file COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|RUN <QT>HELLO<QT>\\r|--keys-at|13000|Klotz\\r|--keys-at|15000|PRINT TIMER > 5\\r|--dump-text-at|17000"
            -DEXPECT_EXIT=0 "-DEXPECT=Hello, World!|Nice to meet you, Klotz!|PRINT TIMER > 5<LF>-1<LF>Ok"
            "-DREJECT=protected|error|Error" -P ${HOST_CASE_SCRIPT})
        # A: stays read-only: SAVE (changed sectors) gives "Disk write protected"
        add_test(NAME basic_save_refused COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|10 PRINT 1\\rSAVE <QT>X<QT>\\r|--dump-text-at|14000"
            -DEXPECT_EXIT=0 "-DEXPECT=SAVE <QT>X<QT><LF>Disk write protected" -P ${HOST_CASE_SCRIPT})
        # three Space drops: the score counts the rows fallen (whatever pieces the seed gives)
        add_test(NAME klotz_drop COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=${KLOTZ_RUN}|--keys-at|19000| |--keys-at|21000| |--keys-at|23000| |--dump-text-at|25000"
            -DEXPECT_EXIT=0 "-DEXPECT=KLOTZ|Rows             0"
            "-DREJECT=Score            0|error|Error|GAME  OVER" -P ${HOST_CASE_SCRIPT})
        # unmoved drops pile up in the middle until the game is over; N leaves with the score
        set(KLOTZ_DROPS "")
        foreach(i RANGE 0 23)
            math(EXPR t "19000 + ${i} * 1500")
            string(APPEND KLOTZ_DROPS "|--keys-at|${t}| ")
        endforeach()
        add_test(NAME klotz_gameover COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=${KLOTZ_RUN}${KLOTZ_DROPS}|--keys-at|58000|n|--dump-text-at|61000"
            -DEXPECT_EXIT=0 "-DEXPECT=Thanks for playing KLOTZ. Score:|<LF>Ok"
            "-DREJECT=Score: 0<LF>|error|Error" -P ${HOST_CASE_SCRIPT})
        # HELLO.BAS asks for the name and greets in colour
        add_test(NAME hello_bas COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|GWBASIC\\r|--keys-at|10000|LOAD <QT>HELLO<QT>\\r|--keys-at|12000|RUN\\r|--keys-at|14000|Klotz\\r|--dump-text-at|16000"
            -DEXPECT_EXIT=0 "-DEXPECT=Hello, World!|What is your name? Klotz|Nice to meet you, Klotz!|LOAD <QT>KLOTZ<QT> and RUN"
            "-DREJECT=error|Error" -P ${HOST_CASE_SCRIPT})
        # T task 2: Shift+Home selects in FreeDOS EDIT (the xterm sequence ESC [ 1 ; 2 H: Shift held around Home). The text
        # is typed, then Shift+Home and Del in two entries (the held Shift lets go 150 ms after the key, as with a
        # terminal): the line is empty, the next character stands alone. Without a selection Del would only remove
        # the "h" ("Zello world"). Then three Shift+Right in ONE entry select three characters (the
        # Shift release waits until EDIT has fetched all queued arrows): "hello world" -> "Ylo world"
        add_test(NAME edit_shift_select COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--keys-at|6000|A:\\x5cBIN\\x5cEDIT T.TXT\\r|--keys-at|14000|hello world|--keys-at|20000|{SHIFT+HOME}|--keys-at|22000|{DEL}|--keys-at|24000|Z|--keys-at|25000|{ENTER}hello world|--keys-at|31000|{HOME}|--keys-at|32000|{SHIFT+RIGHT}{SHIFT+RIGHT}{SHIFT+RIGHT}|--keys-at|34000|{DEL}|--keys-at|35000|Y|--dump-text-at|38000"
            -DEXPECT_EXIT=0 "-DEXPECT=FreeDOS Edit|T.TXT|<xE2><x94><x82><xE2><x94><x82>Z   |<xE2><x94><x82><xE2><x94><x82>Ylo world" "-DREJECT=ello world<LF>|rror" -P ${HOST_CASE_SCRIPT})

        # U3 task 4: FreeDOS onto C: without tools - from the boot floppy on a blank 16 MB chip: FDISK (one primary
        # partition over the whole disk, active; FreeDOS FDISK 1.4.3 batch options), {RESET} (Ctrl+] b: C: flushed, the
        # machine reset; the MBR finds no system and gives up with INT 18h -> A:), FORMAT C: /S, the BASIC files and an
        # AUTOEXEC.BAT (no date/time prompt) onto C:, {RESET}: boots from C: (default order C:, A:). The NOR image stays
        # as hdd_freedos.nor and the C: image as hdd_freedos.img (--hdd-export) for the later tasks (never committed).
        set(HDD_FREEDOS_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_freedos.nor)
        set(HDD_FREEDOS_IMG ${CMAKE_CURRENT_BINARY_DIR}/hdd_freedos.img)
        add_test(NAME hdd_guest_install COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${HDD_FREEDOS_NOR}|${HDD_FREEDOS_IMG}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_FREEDOS_NOR}|--hdd-export|${HDD_FREEDOS_IMG}|--keys-at|6000|FDISK 1 /PRI:MAX /ACTIVATE:1\\r|--keys-at|12000|{RESET}|--keys-at|20000|FORMAT C: /S /V:RP2ATU\\r|--keys-at|22000|YES\\r|--keys-at|30000|COPY A:\\x5cBASIC\\x5c*.* C:\\x5c\\r|--keys-at|34000|ECHO @ECHO OFF>C:\\x5cAUTOEXEC.BAT\\r|--keys-at|36000|{RESET}|--keys-at|44000|DIR C:\\r|--dump-text-at|48000"
            -DEXPECT_EXIT=0
            "-DEXPECT=FreeDOS kernel|C: HD1, Pri[ 1]|C:\\>DIR C:|Volume in drive C is RP2ATU|KERNEL   SYS|COMMAND  COM|GWBASIC  EXE|KLOTZ    BAS|AUTOEXEC BAT"
            "-DREJECT=Booting from A:|(empty)|Abort|rror" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(hdd_guest_install PROPERTIES FIXTURES_SETUP hdd_freedos)
        # C: checks: CHKDSK from the floppy (A:\BIN), a clean result has none of these lines
        set(HDD_CHKDSK_BAD "Found |Errors were found|FATs are different|rror|Abort|Booting from A:")
        # power cut while idle: a file copied to C:, 5 s later the process ends without a flush (power off) - the 1 s
        # idle sync has written it; the next start boots from C:, CHKDSK is clean and the file is there
        set(HDD_CUT_IDLE_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_cut_idle.nor)
        add_test(NAME hdd_cut_idle COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${HDD_CUT_IDLE_NOR}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_IDLE_NOR}|--hdd-cut-after|0|--keys-at|5000|COPY A:\\x5cREADME.TXT C:\\x5cIDLE.TXT\\r|--dump-text-at|10000"
            -DEXPECT_EXIT=0 "-DEXPECT=Booting from C:|A:\\README.TXT =>> C:\\IDLE.TXT" -P ${HOST_CASE_SCRIPT})
        add_test(NAME hdd_cut_idle_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_IDLE_NOR}|--keys-at|5000|A:\\x5cBIN\\x5cCHKDSK C:\\r|--keys-at|30000|DIR C:\\x5cIDLE.TXT\\r|--dump-text-at|33000"
            -DEXPECT_EXIT=0 "-DEXPECT=ChkDsk beta|in a total of 7 files|number of free clusters<LF>C:\\>DIR C:\\IDLE.TXT|IDLE     TXT"
            "-DREJECT=${HDD_CHKDSK_BAD}|File not found" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(hdd_cut_idle PROPERTIES FIXTURES_REQUIRED hdd_freedos FIXTURES_SETUP hdd_cut_idle)
        set_tests_properties(hdd_cut_idle_check PROPERTIES FIXTURES_REQUIRED hdd_cut_idle)
        # power cut while writing: a FOR loop copies GWBASIC.EXE eight times, the 300th NOR operation after its start
        # is cut (exit 75; at the time of writing that leaves 13 lost clusters). Next start: boots from C:, CHKDSK /F
        # repairs, then a second CHKDSK (after CLS) is clean.
        set(HDD_CUT_WRITE_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_cut_write.nor)
        set(HDD_CHKDSK_FIX "--keys-at|5000|A:\\x5cBIN\\x5cCHKDSK C: /F\\r|--keys-at|35000|CLS\\r|--keys-at|36000|A:\\x5cBIN\\x5cCHKDSK C:\\r|--dump-text-at|62000")
        add_test(NAME hdd_cut_write COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${HDD_CUT_WRITE_NOR}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_WRITE_NOR}|--hdd-cut-from|5000|--hdd-cut-after|300|--keys-at|5000|FOR %F IN (1 2 3 4 5 6 7 8) DO COPY A:\\x5cBASIC\\x5cGWBASIC.EXE C:\\x5cG%F.EXE\\r|--dump-text-at|30000"
            -DEXPECT_EXIT=75 "-DEXPECT=[hdd] power cut after 300 ops" -P ${HOST_CASE_SCRIPT})
        add_test(NAME hdd_cut_write_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_WRITE_NOR}|${HDD_CHKDSK_FIX}"
            -DEXPECT_EXIT=0 "-DEXPECT=C:\\>A:\\BIN\\CHKDSK C:<LF>ChkDsk|number of free clusters<LF>C:\\>"
            "-DREJECT=${HDD_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(hdd_cut_write PROPERTIES FIXTURES_REQUIRED hdd_freedos FIXTURES_SETUP hdd_cut_write)
        set_tests_properties(hdd_cut_write_check PROPERTIES FIXTURES_REQUIRED hdd_cut_write)
        # power cut during the restart flush: a copy, at once Ctrl+] b - the flush of the dirty lines is cut at its
        # 100th NOR operation; next start as above
        set(HDD_CUT_FLUSH_NOR ${CMAKE_CURRENT_BINARY_DIR}/hdd_cut_flush.nor)
        add_test(NAME hdd_cut_flush COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${HDD_CUT_FLUSH_NOR}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_FLUSH_NOR}|--hdd-cut-from|5500|--hdd-cut-after|100|--keys-at|5000|COPY A:\\x5cBASIC\\x5cGWBASIC.EXE C:\\x5cF.EXE\\r|--keys-at|5500|{RESET}|--dump-text-at|9000"
            -DEXPECT_EXIT=75 "-DEXPECT=[hdd] power cut after 100 ops" -P ${HOST_CASE_SCRIPT})
        add_test(NAME hdd_cut_flush_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${HDD_CUT_FLUSH_NOR}|${HDD_CHKDSK_FIX}"
            -DEXPECT_EXIT=0 "-DEXPECT=C:\\>A:\\BIN\\CHKDSK C:<LF>ChkDsk|number of free clusters<LF>C:\\>"
            "-DREJECT=${HDD_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(hdd_cut_flush PROPERTIES FIXTURES_REQUIRED hdd_freedos FIXTURES_SETUP hdd_cut_flush)
        set_tests_properties(hdd_cut_flush_check PROPERTIES FIXTURES_REQUIRED hdd_cut_flush)

        # U5 task 3: drive B: in the simulated program flash region (--bflash <file>: the raw 768 KB region image; only
        # in the build dir, never committed). First start without a file: erase-all + the empty 720 KB disk; box "Floppy B:"
        # (boot_ok.img as A:: the box stays on the screen), the exported disk (--bflash-export) is read with
        # tools/fat12.py; then DOS on it: DIR shows the label, CHKDSK the free space (FreeDOS DIR prints no free line
        # for an empty disk).
        set(BDRIVE_BLANK ${CMAKE_CURRENT_BINARY_DIR}/bdrive_blank.flash)
        set(BDRIVE_BLANK_IMG ${CMAKE_CURRENT_BINARY_DIR}/bdrive_blank.img)
        set(BDRIVE_CHKDSK_BAD "Found |Errors were found|FATs are different|rror|Abort|Not ready")
        add_test(NAME bdrive_first_format COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${BDRIVE_BLANK}"
            "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--bflash|${BDRIVE_BLANK}|--bflash-export|${BDRIVE_BLANK_IMG}|--dump-text-at|3000"
            -DEXPECT_EXIT=0 "-DEXPECT=Floppy B:     : 720 KB (flash)|Booting from A:|BOOT OK"
            "-DPOST_CHECK=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|${BDRIVE_BLANK_IMG}"
            -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_first_format PROPERTIES FIXTURES_SETUP bdrive_blank)
        set(BDRIVE_DOS ${CMAKE_CURRENT_BINARY_DIR}/bdrive_dos.flash)
        add_test(NAME bdrive_blank_dos COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${BDRIVE_DOS}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_DOS}|--keys-at|6000|DIR B:\\r|--keys-at|8000|A:\\x5cBIN\\x5cCHKDSK B:\\r|--dump-text-at|20000"
            -DEXPECT_EXIT=0
            "-DEXPECT=A:\\>DIR B:<LF> Volume in drive B is RP2ATU B|Volume label is RP2ATU B|730.112 bytes available on the volume|713 number of free clusters"
            "-DREJECT=${BDRIVE_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_blank_dos PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # the data survive the end of the run (flush + save) and the next start: a file copied to B:, read in a second run
        set(BDRIVE_PERSIST ${CMAKE_CURRENT_BINARY_DIR}/bdrive_persist.flash)
        add_test(NAME bdrive_persist COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${BDRIVE_PERSIST}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_PERSIST}|--keys-at|6000|COPY A:\\x5cBASIC\\x5cKLOTZ.BAS B:\\x5c\\r|--dump-text-at|9000"
            -DEXPECT_EXIT=0 "-DEXPECT=A:\\BASIC\\KLOTZ.BAS =>> B:\\KLOTZ.BAS" -P ${HOST_CASE_SCRIPT})
        add_test(NAME bdrive_persist_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_PERSIST}|--keys-at|6000|TYPE B:\\x5cKLOTZ.BAS\\r|--dump-text-at|12000"
            -DEXPECT_EXIT=0 "-DEXPECT=10010 DATA <QT>Bar4<QT>, 6, 4, 4, 0,1, 1,1, 2,1, 3,1<LF>A:\\>"
            "-DREJECT=File not found|rror" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_persist PROPERTIES FIXTURES_REQUIRED bdrive_blank FIXTURES_SETUP bdrive_persist)
        set_tests_properties(bdrive_persist_check PROPERTIES FIXTURES_REQUIRED bdrive_persist)
        # power cut in the middle of a COPY loop to B: (cut at the 900th flash operation after 5 s: two files done, a
        # journal record open); the next start recovers the record, CHKDSK /F, then a second CHKDSK is clean
        set(BDRIVE_CUT ${CMAKE_CURRENT_BINARY_DIR}/bdrive_cut_write.flash)
        add_test(NAME bdrive_cut_write COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_PERSIST}|${BDRIVE_CUT}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_CUT}|--bflash-cut-from|5000|--bflash-cut-after|900|--keys-at|5000|FOR %F IN (1 2 3 4 5 6 7 8) DO COPY A:\\x5cBASIC\\x5cGWBASIC.EXE B:\\x5cG%F.EXE\\r|--dump-text-at|40000"
            -DEXPECT_EXIT=75 "-DEXPECT=[bflash] power cut after 900 ops" -P ${HOST_CASE_SCRIPT})
        add_test(NAME bdrive_cut_write_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_CUT}|--keys-at|5000|A:\\x5cBIN\\x5cCHKDSK B: /F\\r|--keys-at|35000|CLS\\r|--keys-at|36000|A:\\x5cBIN\\x5cCHKDSK B:\\r|--dump-text-at|62000"
            -DEXPECT_EXIT=0 "-DEXPECT=A:\\>A:\\BIN\\CHKDSK B:<LF>ChkDsk|number of free clusters<LF>A:\\>"
            "-DREJECT=${BDRIVE_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_cut_write PROPERTIES FIXTURES_REQUIRED bdrive_persist FIXTURES_SETUP bdrive_cut)
        set_tests_properties(bdrive_cut_write_check PROPERTIES FIXTURES_REQUIRED bdrive_cut)
        # FORMAT B: (INT 13h AH=05h accepted without writing; FreeDOS FORMAT 0.92a: "FORMAT B: /U /V:label",
        # ENTER at "Insert new diskette", N at "Format another"): a file on B: is gone, DIR empty, CHKDSK clean
        set(BDRIVE_FORMAT ${CMAKE_CURRENT_BINARY_DIR}/bdrive_format.flash)
        add_test(NAME bdrive_format COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${BDRIVE_FORMAT}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_FORMAT}|--keys-at|6000|COPY A:\\x5cREADME.TXT B:\\r|--keys-at|8000|A:\\x5cBIN\\x5cFORMAT B: /U /V:FMTTEST\\r|--keys-at|10000|\\r|--keys-at|30000|n\\r|--keys-at|32000|CLS\\r|--keys-at|33000|DIR B:\\r|--keys-at|35000|A:\\x5cBIN\\x5cCHKDSK B:\\r|--dump-text-at|50000"
            -DEXPECT_EXIT=0
            "-DEXPECT=Volume in drive B is FMTTEST<LF> Volume Serial Number is|File not found.<LF>A:\\>A:\\BIN\\CHKDSK B:|0 bytes in a total of 0 files|730.112 bytes available on the volume"
            "-DREJECT=${BDRIVE_CHKDSK_BAD}|README" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_format PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # a B: header of another format version (tools/hexfile.py bversion): box "incompatible" + note, B: not attached
        # (INT 13h 80h: unit test), A: boots; the region is left untouched. Then with FreeDOS on C: (hdd_guest_install):
        # C: boots and A: and C: work as usual.
        set(BDRIVE_INCOMPAT ${CMAKE_CURRENT_BINARY_DIR}/bdrive_incompat.flash)
        set(BDRIVE_INCOMPAT_NOR ${CMAKE_CURRENT_BINARY_DIR}/bdrive_incompat_c.nor)
        add_test(NAME bdrive_incompatible COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${HEXFILE_ARGS}|bversion|${BDRIVE_BLANK}|${BDRIVE_INCOMPAT}|2"
            "-DARGS=--headless|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--bflash|${BDRIVE_INCOMPAT}|--dump-text-at|3000"
            -DEXPECT_EXIT=0
            "-DEXPECT=Floppy B:     : incompatible|B: incompatible format - not attached<LF>Booting from A:<LF>BOOT OK"
            "-DPOST_CHECK=${HEXFILE_ARGS}|bheader|${BDRIVE_INCOMPAT}|2" -P ${HOST_CASE_SCRIPT})
        add_test(NAME bdrive_incompatible_dos COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${BDRIVE_INCOMPAT_NOR}"
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${BDRIVE_INCOMPAT}|--hdd|${BDRIVE_INCOMPAT_NOR}|--keys-at|6000|DIR A:\\x5cBASIC\\r|--keys-at|8000|DIR C:\\r|--dump-text-at|12000"
            -DEXPECT_EXIT=0 "-DEXPECT=KLOTZ    BAS|C:\\>DIR C:<LF> Volume in drive C is RP2ATU|KERNEL   SYS"
            "-DREJECT=rror|Not ready" "-DPOST_CHECK=${HEXFILE_ARGS}|bheader|${BDRIVE_INCOMPAT}|2" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(bdrive_incompatible_dos PROPERTIES FIXTURES_REQUIRED "bdrive_incompat;hdd_freedos")
        set_tests_properties(bdrive_incompatible PROPERTIES FIXTURES_SETUP bdrive_incompat)
        set_tests_properties(bdrive_incompatible PROPERTIES FIXTURES_REQUIRED bdrive_blank)

        # U5 task 5: the hand-over of B: / C: to the PC through the setup ("USB: B: to PC" / "USB: C: to PC") with the
        # runner's simulated PC (--usb-pc touch/put:/get:/scatter:/eject/unmount/wait:/none; it drives usb_msc like
        # TinyUSB + Windows and serves the mailbox like core 0). Times after a restart by the runner: r<n>+<ms>, after the
        # PC's mount: m<n>+<ms>. Images only in the build dir. Integrity: the drive as the guest reads it at the end
        # (--bflash-export / --hdd-export) is compared bit by bit with the image the PC wrote or read.
        set(USB_SETUP_B "--keys-at|300|{DEL}|--keys-at|600|{UP}|--keys-at|800|{ENTER}")
        # the PC's B: image: the empty disk (bdrive_first_format) + GAP.BIN (3 clusters), HELLO.TXT, GAP.BIN deleted,
        # BIG.BIN (152 000 pseudo-random bytes, fragmented around HELLO.TXT's cluster) - tools/fat12.py add
        set(USB_PC_IMG_STEPS "GAP.BIN|random:3000|HELLO.TXT|text:Hello from the PC\\nsecond line\\n|GAP.BIN|-|BIG.BIN|random:152000")
        # the PC -> DOS: the PC reads what Windows reads after the mount (touch), writes the whole image (put) and ejects
        # (SYNCHRONIZE CACHE, PREVENT ALLOW, START STOP); the restart boots A:, DOS lists and types the files on B:;
        # B: at the end == the PC's image
        set(USB_PC_IMG ${CMAKE_CURRENT_BINARY_DIR}/usb_pc.img)
        set(USB_PC_TO_DOS ${CMAKE_CURRENT_BINARY_DIR}/usb_pc_to_dos.flash)
        add_test(NAME usb_b_pc_to_dos COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_PC_TO_DOS}"
            "-DPRE_COMMAND2=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|add|${BDRIVE_BLANK_IMG}|${USB_PC_IMG}|${USB_PC_IMG_STEPS}"
            "-DARGS=--headless|--post-window|on|--floppy|${BOOTDISK_IMG}|--bflash|${USB_PC_TO_DOS}|--bflash-export|${USB_PC_TO_DOS}.img|--usb-pc|touch|--usb-pc|put:${USB_PC_IMG}|--usb-pc|eject|${USB_SETUP_B}|--keys-at|r1+8000|DIR B:\\r|--keys-at|r1+9000|TYPE B:\\x5cHELLO.TXT\\r|--dump-text-at|r1+11000"
            -DEXPECT_EXIT=0
            "-DEXPECT=[setup] USB: B: to PC<CR><LF>[setup] usb: prepare|[usb-pc] mounted: RP2AT-UART drive, 1448 sectors|[usb-pc] touch: 64 sectors|[usb-pc] put |: 720 KB in|[usb-pc] eject (SYNCHRONIZE CACHE ok, PREVENT ALLOW ok, START STOP ok)|[setup] usb: saving|[setup] USB done, restarting|[usb] B: export ended|wrote 720 KB; retries 0, timeouts 0, rejected 0|BIG      BIN       152,000|A:\\>TYPE B:\\HELLO.TXT<LF>Hello from the PC<LF>second line<LF>A:\\>"
            "-DREJECT=failed|rror|File not found"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_PC_TO_DOS}.img|${USB_PC_IMG}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_b_pc_to_dos PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # the same files the Explorer way (scatter: read the disk, write only the changed sectors in pieces of <= 3
        # sectors, the FAT first and again at the end, the data runs backwards, READ10s in between); B: at the end ==
        # the PC's image, DOS reads the fragmented BIG.BIN back (COPY to NUL) and types HELLO.TXT
        set(USB_SCATTER ${CMAKE_CURRENT_BINARY_DIR}/usb_scatter.flash)
        add_test(NAME usb_b_scatter COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_SCATTER}"
            "-DPRE_COMMAND2=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|add|${BDRIVE_BLANK_IMG}|${USB_SCATTER}.pc|${USB_PC_IMG_STEPS}"
            "-DARGS=--headless|--post-window|on|--floppy|${BOOTDISK_IMG}|--bflash|${USB_SCATTER}|--bflash-export|${USB_SCATTER}.img|--usb-pc|touch|--usb-pc|scatter:${USB_SCATTER}.pc|--usb-pc|eject|${USB_SETUP_B}|--keys-at|r1+8000|COPY B:\\x5cBIG.BIN NUL\\r|--keys-at|r1+10000|TYPE B:\\x5cHELLO.TXT\\r|--dump-text-at|r1+12000"
            -DEXPECT_EXIT=0
            "-DEXPECT=[usb-pc] scatter: 303 changed sectors in 4 runs|write pieces|[usb-pc] eject (SYNCHRONIZE CACHE ok|[usb] B: export ended|timeouts 0, rejected 0|B:\\BIG.BIN =>> NUL|A:\\>TYPE B:\\HELLO.TXT<LF>Hello from the PC<LF>second line<LF>A:\\>"
            "-DREJECT=failed|rror|File not found"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_SCATTER}.img|${USB_SCATTER}.pc" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_b_scatter PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # DOS -> the PC: COPY to B:, {RESET}, setup, the PC reads the whole disk (get) and ejects; tools/fat12.py finds
        # README.TXT in the PC's image equal to the original on A:, and the PC's image == B: at the end
        set(USB_DOS_TO_PC ${CMAKE_CURRENT_BINARY_DIR}/usb_dos_to_pc.flash)
        set(USB_DOS_TO_PC_IMG ${CMAKE_CURRENT_BINARY_DIR}/usb_dos_to_pc.img)
        add_test(NAME usb_b_dos_to_pc COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_DOS_TO_PC}"
            "-DPRE_COMMAND2=${CMAKE_COMMAND}|-E|rm|-f|${USB_DOS_TO_PC_IMG}"
            "-DARGS=--headless|--post-window|on|--floppy|${BOOTDISK_IMG}|--bflash|${USB_DOS_TO_PC}|--bflash-export|${USB_DOS_TO_PC}.img|--usb-pc|touch|--usb-pc|get:${USB_DOS_TO_PC_IMG}|--usb-pc|eject|--keys-at|8000|COPY A:\\x5cREADME.TXT B:\\x5c\\r|--keys-at|10000|{RESET}|--keys-at|r1+300|{DEL}|--keys-at|r1+600|{UP}|--keys-at|r1+800|{ENTER}|--dump-text-at|r2+1000"
            -DEXPECT_EXIT=0
            "-DEXPECT=[usb-pc] get|: 724 KB in|[usb-pc] eject|[usb] B: export ended|read 756 KB, wrote 0 KB; retries 0, timeouts 0, rejected 0|Press DEL or F2 for Setup"
            "-DREJECT=failed"
            "-DPOST_CHECK=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|cmp|${USB_DOS_TO_PC_IMG}|README.TXT|${BOOTDISK_IMG}|README.TXT"
            "-DPOST_CHECK2=${CMAKE_COMMAND}|-E|compare_files|${USB_DOS_TO_PC_IMG}|${USB_DOS_TO_PC}.img" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_b_dos_to_pc PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # C: -> the PC: FreeDOS C: (hdd_guest_install), "USB: C: to PC" (the last action without B:), the PC reads the
        # whole C: (32 256 sectors) - equal to hdd_freedos.img (--hdd-export of the install); the NOR is not written
        set(USB_C_GET_NOR ${CMAKE_CURRENT_BINARY_DIR}/usb_c_get.nor)
        set(USB_C_GET_IMG ${CMAKE_CURRENT_BINARY_DIR}/usb_c_get.img)
        add_test(NAME usb_c_get COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${USB_C_GET_NOR}"
            "-DPRE_COMMAND2=${CMAKE_COMMAND}|-E|rm|-f|${USB_C_GET_IMG}"
            "-DARGS=--headless|--post-window|on|--hdd|${USB_C_GET_NOR}|--usb-pc|touch|--usb-pc|get:${USB_C_GET_IMG}|--usb-pc|eject|${USB_SETUP_B}|--dump-text-at|r1+500"
            -DEXPECT_EXIT=0
            "-DEXPECT=[setup] USB: C: to PC|[usb-pc] mounted: RP2AT-UART drive, 32256 sectors|: 16128 KB in|[usb] C: export ended|wrote 0 KB|timeouts 0, rejected 0|Press DEL or F2 for Setup"
            "-DREJECT=failed"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_C_GET_IMG}|${HDD_FREEDOS_IMG}"
            "-DPOST_CHECK2=${CMAKE_COMMAND}|-E|compare_files|${USB_C_GET_NOR}|${HDD_FREEDOS_NOR}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_c_get PROPERTIES FIXTURES_REQUIRED hdd_freedos)
        # an image from the PC onto C:: a blank chip, setup "Erase C:" (then C: is READY), F10; setup again: "USB:
        # C: to PC", the PC writes hdd_freedos.img (over the dirty cap: HDD_CACHE_RETRY) and ejects; right after the
        # restart (no DOS yet) C: == hdd_freedos.img (--hdd-export). usb_c_put_boot then boots it: DIR shows
        # GWBASIC.EXE, CHKDSK is clean
        set(USB_C_PUT_NOR ${CMAKE_CURRENT_BINARY_DIR}/usb_c_put.nor)
        add_test(NAME usb_c_put COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|rm|-f|${USB_C_PUT_NOR}"
            "-DARGS=--headless|--post-window|on|--hdd|${USB_C_PUT_NOR}|--hdd-export|${USB_C_PUT_NOR}.img|--usb-pc|touch|--usb-pc|put:${HDD_FREEDOS_IMG}|--usb-pc|eject|--keys-at|300|{DEL}|--keys-at|600|{UP}|--keys-at|800|{ENTER}|--keys-at|1000|y|--keys-at|6000|{F10}|--keys-at|r1+300|{DEL}|--keys-at|r1+600|{UP}|--keys-at|r1+800|{ENTER}|--dump-text-at|r2+200"
            -DEXPECT_EXIT=0
            "-DEXPECT=[setup] C: erased|[setup] USB: C: to PC|: 16128 KB in|[usb] C: export ended|wrote 16128 KB|timeouts 0, rejected 0"
            "-DREJECT=failed"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_C_PUT_NOR}.img|${HDD_FREEDOS_IMG}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_c_put PROPERTIES FIXTURES_REQUIRED hdd_freedos FIXTURES_SETUP usb_c_put)
        add_test(NAME usb_c_put_boot COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--hdd|${USB_C_PUT_NOR}|--keys-at|6000|DIR C:\\r|--keys-at|8000|A:\\x5cBIN\\x5cCHKDSK C:\\r|--dump-text-at|38000"
            -DEXPECT_EXIT=0
            "-DEXPECT=GWBASIC  EXE|C:\\>A:\\BIN\\CHKDSK C:<LF>ChkDsk|number of free clusters<LF>C:\\>"
            "-DREJECT=${HDD_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_c_put_boot PROPERTIES FIXTURES_REQUIRED usb_c_put)
        # Esc while the PC has B:: the question, N goes back, Esc + Y ends it; nothing written, the restart boots (keys
        # timed from the PC's mount)
        set(USB_ESC_FLASH ${CMAKE_CURRENT_BINARY_DIR}/usb_esc.flash)
        add_test(NAME usb_esc_confirm COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}"
            "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--bflash|${USB_ESC_FLASH}|--usb-pc|touch|--usb-pc|wait:10000|${USB_SETUP_B}|--keys-at|m1+500|{ESC}|--keys-at|m1+800|n|--keys-at|m1+1100|{ESC}|--keys-at|m1+1200|{F10}|--keys-at|m1+1400|y|--dump-text-at|r1+3000"
            -DEXPECT_EXIT=0
            "-DEXPECT=[setup] usb: exported<CR><LF>[setup] usb: confirm<CR><LF>[setup] usb: exported<CR><LF>[setup] usb: confirm<CR><LF>[setup] usb: saving<CR><LF>[setup] usb: restart|wrote 0 KB|Floppy B:     : 720 KB (flash)|BOOT OK"
            "-DREJECT=[usb-pc] eject|[setup] saved"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_ESC_FLASH}|${BDRIVE_BLANK}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_esc_confirm PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # the status page of the real export while the question is open
        add_test(NAME usb_status_page COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_page"
            "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--bflash|${USB_ESC_FLASH}_page|--usb-pc|get:${CMAKE_CURRENT_BINARY_DIR}/usb_status_page.img|${USB_SETUP_B}|--keys-at|m1+1500|{ESC}|--dump-text-at|m1+1800"
            -DEXPECT_EXIT=0
            "-DEXPECT=RP2AT-UART BIOS Setup|USB drive     : B: (720 KB floppy, flash)|Status        : The PC has not ejected B:. Disconnect anyway? (Y/N)|Read by the PC: 724 KB|Written by PC : 0 KB|Eject the drive on the PC to end|Y Disconnect  N Back"
            "-DREJECT=Load Defaults" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_status_page PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # no PC at all (--usb-pc none): "Connect the Zero's USB-C port to the PC", Esc ends it without a question
        add_test(NAME usb_esc_no_host COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_nohost"
            "-DARGS=--headless|--post-window|on|--floppy|${CMAKE_CURRENT_BINARY_DIR}/boot_ok.img|--bflash|${USB_ESC_FLASH}_nohost|--usb-pc|none|${USB_SETUP_B}|--keys-at|3000|{ESC}|--dump-text-at|r1+3000"
            -DEXPECT_EXIT=0
            "-DEXPECT=[setup] usb: wait host<CR><LF>[setup] usb: saving|[setup] usb: restart|[usb] B: export ended|BOOT OK"
            "-DREJECT=[usb-pc] mounted|usb: confirm|usb: exported"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_ESC_FLASH}_nohost|${BDRIVE_BLANK}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_esc_no_host PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # "safely remove hardware" instead of an eject (tud_umount_cb) also ends it; the PC's file is on B:
        set(USB_UNMOUNT_FLASH ${CMAKE_CURRENT_BINARY_DIR}/usb_unmount.flash)
        add_test(NAME usb_b_unmount COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_UNMOUNT_FLASH}"
            "-DPRE_COMMAND2=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|add|${BDRIVE_BLANK_IMG}|${USB_UNMOUNT_FLASH}.pc|HELLO.TXT|text:Unmounted\\n"
            "-DARGS=--headless|--post-window|on|--floppy|${BOOTDISK_IMG}|--bflash|${USB_UNMOUNT_FLASH}|--bflash-export|${USB_UNMOUNT_FLASH}.img|--usb-pc|put:${USB_UNMOUNT_FLASH}.pc|--usb-pc|unmount|${USB_SETUP_B}|--keys-at|r1+8000|TYPE B:\\x5cHELLO.TXT\\r|--dump-text-at|r1+10000"
            -DEXPECT_EXIT=0 "-DEXPECT=[usb-pc] unmount|[setup] usb: saving|A:\\>TYPE B:\\HELLO.TXT<LF>Unmounted<LF>A:\\>"
            "-DREJECT=[usb-pc] eject|failed|File not found"
            "-DPOST_CHECK=${CMAKE_COMMAND}|-E|compare_files|${USB_UNMOUNT_FLASH}.img|${USB_UNMOUNT_FLASH}.pc" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_b_unmount PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        # which actions the setup offers: B: only without a NOR; B: but no C: with an empty C:; both with a
        # ready C:; no C: with "Hard Disk C: Off" (changed in the setup, F10, setup again)
        add_test(NAME usb_actions_b_only COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_a1"
            "-DARGS=--headless|--post-window|on|--bflash|${USB_ESC_FLASH}_a1|--usb-pc|none|--keys-at|300|{DEL}|--dump-text-at|800"
            -DEXPECT_EXIT=0 "-DEXPECT=Load Defaults|USB: B: to PC" "-DREJECT=USB: C: to PC|Erase C:" -P ${HOST_CASE_SCRIPT})
        add_test(NAME usb_actions_c_empty COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_a2"
            "-DPRE_COMMAND2=${CMAKE_COMMAND}|-E|rm|-f|${CMAKE_CURRENT_BINARY_DIR}/usb_actions_empty.nor"
            "-DARGS=--headless|--post-window|on|--bflash|${USB_ESC_FLASH}_a2|--hdd|${CMAKE_CURRENT_BINARY_DIR}/usb_actions_empty.nor|--usb-pc|none|--keys-at|300|{DEL}|--dump-text-at|800"
            -DEXPECT_EXIT=0 "-DEXPECT=Erase C: (whole NOR)|USB: B: to PC" "-DREJECT=USB: C: to PC" -P ${HOST_CASE_SCRIPT})
        set(USB_ACTIONS_NOR ${CMAKE_CURRENT_BINARY_DIR}/usb_actions.nor)
        add_test(NAME usb_actions_both COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_a3"
            "-DPRE_COMMAND2=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${USB_ACTIONS_NOR}"
            "-DARGS=--headless|--post-window|on|--bflash|${USB_ESC_FLASH}_a3|--hdd|${USB_ACTIONS_NOR}|--usb-pc|none|--keys-at|300|{DEL}|--dump-text-at|800"
            -DEXPECT_EXIT=0 "-DEXPECT=Erase C: (whole NOR)|USB: B: to PC|USB: C: to PC" -P ${HOST_CASE_SCRIPT})
        add_test(NAME usb_actions_c_off COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_ESC_FLASH}_a4"
            "-DPRE_COMMAND2=${CMAKE_COMMAND}|-E|copy|${HDD_FREEDOS_NOR}|${USB_ACTIONS_NOR}_off"
            "-DARGS=--headless|--post-window|on|--bflash|${USB_ESC_FLASH}_a4|--hdd|${USB_ACTIONS_NOR}_off|--usb-pc|none|--keys-at|300|{DEL}|--keys-at|600|{DOWN}{LEFT}|--keys-at|900|{F10}|--keys-at|r1+300|{DEL}|--dump-text-at|r1+800"
            -DEXPECT_EXIT=0 "-DEXPECT=[setup] saved, restarting|[Off           ]|Erase C: (whole NOR)|USB: B: to PC"
            "-DREJECT=USB: C: to PC" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_actions_b_only usb_actions_c_empty PROPERTIES FIXTURES_REQUIRED bdrive_blank)
        set_tests_properties(usb_actions_both usb_actions_c_off PROPERTIES FIXTURES_REQUIRED "bdrive_blank;hdd_freedos")
        # power cut while B: is written back after the eject (the 3rd flash operation from the export on): the next
        # start recovers the journal record, B: is attached and CHKDSK is clean ("every 4 KB sector old or new")
        set(USB_CUT_FLASH ${CMAKE_CURRENT_BINARY_DIR}/usb_cut.flash)
        add_test(NAME usb_b_cut_saving COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DPRE_COMMAND=${CMAKE_COMMAND}|-E|copy|${BDRIVE_BLANK}|${USB_CUT_FLASH}"
            "-DPRE_COMMAND2=${RP2ATU_PYTHON}|${CMAKE_CURRENT_SOURCE_DIR}/tools/fat12.py|add|${BDRIVE_BLANK_IMG}|${USB_HELLO_IMG}_c|HELLO.TXT|text:Cut\\n"
            "-DARGS=--headless|--post-window|on|--floppy|${BOOTDISK_IMG}|--bflash|${USB_CUT_FLASH}|--bflash-cut-from|900|--bflash-cut-after|3|--usb-pc|put:${USB_HELLO_IMG}_c|--usb-pc|eject|${USB_SETUP_B}|--dump-text-at|r1+3000"
            -DEXPECT_EXIT=75 "-DEXPECT=[usb-pc] eject|[setup] usb: saving|[bflash] power cut after 3 ops" -P ${HOST_CASE_SCRIPT})
        add_test(NAME usb_b_cut_saving_check COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rp2atu_host>
            "-DARGS=--headless|--floppy|${BOOTDISK_IMG}|--bflash|${USB_CUT_FLASH}|--keys-at|6000|A:\\x5cBIN\\x5cCHKDSK B:\\r|--dump-text-at|25000"
            -DEXPECT_EXIT=0 "-DEXPECT=A:\\>A:\\BIN\\CHKDSK B:<LF>ChkDsk|number of free clusters<LF>A:\\>"
            "-DREJECT=${BDRIVE_CHKDSK_BAD}" -P ${HOST_CASE_SCRIPT})
        set_tests_properties(usb_b_cut_saving PROPERTIES FIXTURES_REQUIRED bdrive_blank FIXTURES_SETUP usb_cut)
        set_tests_properties(usb_b_cut_saving_check PROPERTIES FIXTURES_REQUIRED usb_cut)
    else()
        message(STATUS "bootdisk: FreeDOS disks in ${RP2ATU_FREEDOS_DIR} or ${RP2ATU_GWBASIC} missing - "
                       "target bootdisk not built, ctests ${BOOTDISK_TESTS} SKIP")
        foreach(name ${BOOTDISK_TESTS})
            add_test(NAME ${name} COMMAND ${RP2ATU_PYTHON} ${MKBOOTDISK} ${RP2ATU_FREEDOS_DIR} ${RP2ATU_GWBASIC}
                     ${CMAKE_CURRENT_BINARY_DIR}/${name}_skip.img)
        endforeach()
    endif()
    set_tests_properties(${BOOTDISK_TESTS} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    # tools/mkbootdisk.py + tools/fdextract.py unit tests (synthetic FreeDOS disks, no external data)
    add_test(NAME mkbootdisk_py COMMAND ${RP2ATU_PYTHON} -m unittest -q test_mkbootdisk
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    # tools/fetch_third_party.py unit tests (small ZIP archives made by the test, no network)
    add_test(NAME fetch_third_party_py COMMAND ${RP2ATU_PYTHON} -m unittest -q test_fetch_third_party
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    # tools/mkrelease.py unit tests (fake package archives, floppy, UF2 files and SDK made by the test)
    add_test(NAME mkrelease_py COMMAND ${RP2ATU_PYTHON} -m unittest -q test_mkrelease
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    # the git check of the build target "release" (cmake/release.cmake) against a throw-away repository in the build
    # dir; without git the test is not defined
    find_program(RP2ATU_GIT git)
    if(RP2ATU_GIT)
        add_test(NAME release_git_check COMMAND ${CMAKE_COMMAND} -DGIT=${RP2ATU_GIT}
                 -DWORK=${CMAKE_CURRENT_BINARY_DIR}/release_git_check
                 -DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/release.cmake
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/test_release_git.cmake)
    else()
        message(STATUS "git not found: ctest release_git_check not defined")
    endif()
    # Wiring diagrams of the build guide: docs/images/wiring-*.svg/.md are generated by tools/diagrams/mkdiagrams.py
    # and committed, the tables also between marker lines in docs/hardware.md; diagrams_up_to_date regenerates them
    # into a temporary directory and compares, the tables in docs/hardware.md too (after a change of the model: run the
    # script, then commit the new files). mkdiagrams_py: the generator's unit tests.
    add_test(NAME diagrams_up_to_date COMMAND ${RP2ATU_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/diagrams/mkdiagrams.py
             --check ${CMAKE_CURRENT_SOURCE_DIR}/docs/images)
    add_test(NAME mkdiagrams_py COMMAND ${RP2ATU_PYTHON} -m unittest -q test_mkdiagrams
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools/diagrams)
else()
    # Longer XOSC start-up delay (start-up hardening), for every SDK library
    add_compile_definitions(PICO_XOSC_STARTUP_DELAY_MULTIPLIER=64)

    # U5 task 3: flash image guard for EVERY firmware (cmake/flash_guard.cmake): the image must end at or below
    # RP2ATU_FLASH_IMAGE_END (13F000h, include/rp2atu/flash_layout.h) - above it lie drive B: and the settings sector.
    # Inputs: nm next to objdump, the board's flash size.
    string(REPLACE "objdump" "nm" RP2ATU_NM "${CMAKE_OBJDUMP}")
    if(DEFINED PICO_FLASH_SIZE_BYTES)
        math(EXPR RP2ATU_FLASH_SIZE "${PICO_FLASH_SIZE_BYTES}")
    else()
        # PICO_FLASH_SIZE_BYTES comes from the board header (waveshare_rp2040_zero.h: 2 MB) and is usually not a CMake
        # variable: the guard then assumes the Zero's 2 MB - keep this in step with PICO_BOARD (settings_flash.c and
        # flash_layout.h are checked against the C macro by _Static_assert)
        set(RP2ATU_FLASH_SIZE 2097152)
    endif()
    function(rp2atu_flash_guard target)
        add_custom_command(TARGET ${target} POST_BUILD
                           COMMAND ${CMAKE_COMMAND} -DNM=${RP2ATU_NM} -DELF=$<TARGET_FILE:${target}>
                                   -DFLASH_SIZE=${RP2ATU_FLASH_SIZE}
                                   -DLAYOUT_H=${CMAKE_CURRENT_SOURCE_DIR}/include/rp2atu/flash_layout.h
                                   -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_guard.cmake
                           VERBATIM)
    endfunction()
    # flash_usb_<fw>: picotool load -x -f <fw>.uf2 (-f reboots a running USB-stdio firmware into BOOTSEL first), only
    # when the SDK found or built picotool. The documented way is drag and drop of the .uf2 in BOOTSEL mode. A build
    # environment that brings its own pico_add_flash_targets(<target> <suffix>) gets that one instead.
    function(rp2atu_flash_targets target)
        if(COMMAND pico_add_flash_targets)
            pico_add_flash_targets(${target} _${target})
        elseif(TARGET picotool)
            add_custom_target(flash_usb_${target}
                COMMAND $<TARGET_FILE:picotool> load -x -f
                        "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.uf2"
                DEPENDS ${target}
                USES_TERMINAL
                COMMENT "Flashing ${target} over USB (picotool)")
        endif()
    endfunction()

    add_executable(bench src/hw/main_bench.c src/hw/bench_led.c src/hw/bench_uart.c src/hw/bench_vt.c src/hw/ws2812.c
                         src/hw/bench_psram.c src/hw/bench_clock.c src/hw/board_clock.c src/hw/bench_nor.c src/hw/bench_margin.c src/hw/bench_diag.c
                         src/hw/bench_flash.c src/hw/bench_rtc.c src/hw/rtc_i2c.c
                         src/hw/psram_spi.c src/hw/psram_qpi.c src/hw/qspi_bus.c src/hw/nor_spi.c)
    target_include_directories(bench PRIVATE src/hw)
    target_link_libraries(bench rp2atu_core pico_stdlib pico_unique_id hardware_pio hardware_clocks hardware_spi
                          hardware_dma hardware_uart hardware_gpio hardware_vreg hardware_adc hardware_pll hardware_watchdog
                          hardware_flash pico_flash pico_multicore hardware_i2c)
    # the QPI transfer loops run with interrupts off and CS low: -O2 even in the Debug preset (tCEM, `p speed`); the
    # NOR read loop must keep up with the state machine and the NOR transaction encoder runs once per transaction
    set_source_files_properties(src/hw/psram_qpi.c src/hw/nor_spi.c src/core/nor_cmd.c src/core/nor_dev.c
                                PROPERTIES COMPILE_OPTIONS "-O2")
    target_compile_options(bench PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(bench PRIVATE PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
                               RU_BOARD_NAME="${PICO_BOARD}" RP2ATU_SYS_KHZ=${RP2ATU_SYS_KHZ})
    rp2atu_set_program_info(bench)
    add_dependencies(bench rp2atu_build_id)   # build_id.h: the banner (version + build date, no __TIME__)
    pico_enable_stdio_usb(bench 1)
    pico_enable_stdio_uart(bench 0)
    # the flash guard before the extra outputs - POST_BUILD steps run in order, so a too-big image never
    # gets a fresh .uf2/.bin/.hex (the guard also deletes old ones when it fails)
    rp2atu_flash_guard(bench)
    pico_add_extra_outputs(bench)
    rp2atu_flash_targets(bench)
    # tCEM guard: no call between `cpsid i` and `msr PRIMASK` in the QPI/NOR transfer functions (cmake/qpi_guard.cmake)
    add_custom_command(TARGET bench POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} -DELF=$<TARGET_FILE:bench>
                               -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/qpi_guard.cmake
                       VERBATIM)

    # U1: the machine firmware (core 0: AT machine, PSRAM behind the cache, embedded floppy). The core once more as a
    # unity build at -O3 for the board, its hot paths in RAM (CPU + cache bus callbacks: RP2AT_CPU_HOT_RAM; device hot
    # paths - port dispatch, PIT/PIC/CMOS time keeping, rt clock, CGA card window: RP2AT_DEV_HOT_RAM).
    set(RP2ATU_EMU_SYS_KHZ 252000 CACHE STRING "Start system clock of rp2atu/rp2atu_test in kHz (252000 or 200000)")
    if(NOT RP2ATU_EMU_SYS_KHZ MATCHES "^(200000|252000)$")
        message(FATAL_ERROR "RP2ATU_EMU_SYS_KHZ=${RP2ATU_EMU_SYS_KHZ}: 200000 or 252000")
    endif()
    # U2: QSPI (PSRAM + NOR) timing level of rp2atu/rp2atu_test (rp2atu/qspi_level.h, clock_plan.c): auto = normal, and
    # once more at safe (about half the SCK) if the start-up PSRAM self-test fails (LED orange code 3); normal / safe =
    # that level only. No setup field. The bench keeps its own commands (p safe / n safe).
    set(RP2ATU_QSPI_SPEED auto CACHE STRING "rp2atu/rp2atu_test: QSPI timing level (auto, normal or safe)")
    set_property(CACHE RP2ATU_QSPI_SPEED PROPERTY STRINGS auto normal safe)
    if(RP2ATU_QSPI_SPEED STREQUAL "auto")
        set(RP2ATU_QSPI_SPEED_ID 0)
    elseif(RP2ATU_QSPI_SPEED STREQUAL "normal")
        set(RP2ATU_QSPI_SPEED_ID 1)
    elseif(RP2ATU_QSPI_SPEED STREQUAL "safe")
        set(RP2ATU_QSPI_SPEED_ID 2)
    else()
        message(FATAL_ERROR "RP2ATU_QSPI_SPEED=${RP2ATU_QSPI_SPEED}: auto, normal or safe")
    endif()
    # Probe build: the self-test at the normal level reports a failure (tests the auto fallback on the board)
    option(RP2ATU_QSPI_FAIL_NORMAL "rp2atu/rp2atu_test: inject a failed PSRAM self-test at the normal QSPI level" OFF)
    if(RP2ATU_QSPI_FAIL_NORMAL)
        set(RP2ATU_QSPI_FAIL_NORMAL_ID 1)
    else()
        set(RP2ATU_QSPI_FAIL_NORMAL_ID 0)
    endif()
    # U3 task 2: probe build, falsify the NOR start-up result (A: only must still boot; box and start line show the case):
    # absent (ID 00 00 00), unsupported (ID EF 40 19), readfail (the read check fails at every level: "read check failed"),
    # readfail_normal (fails at the normal level only: PSRAM + NOR move to safe, "Safe (auto)")
    set(RP2ATU_NOR_PROBE off CACHE STRING "rp2atu/rp2atu_test: falsify the NOR start-up (off, absent, unsupported, readfail, readfail_normal)")
    set_property(CACHE RP2ATU_NOR_PROBE PROPERTY STRINGS off absent unsupported readfail readfail_normal)
    if(RP2ATU_NOR_PROBE STREQUAL "off")
        set(RP2ATU_NOR_PROBE_ID 0)
    elseif(RP2ATU_NOR_PROBE STREQUAL "absent")
        set(RP2ATU_NOR_PROBE_ID 1)
    elseif(RP2ATU_NOR_PROBE STREQUAL "unsupported")
        set(RP2ATU_NOR_PROBE_ID 2)
    elseif(RP2ATU_NOR_PROBE STREQUAL "readfail")
        set(RP2ATU_NOR_PROBE_ID 3)
    elseif(RP2ATU_NOR_PROBE STREQUAL "readfail_normal")
        set(RP2ATU_NOR_PROBE_ID 4)
    else()
        message(FATAL_ERROR "RP2ATU_NOR_PROBE=${RP2ATU_NOR_PROBE}: off, absent, unsupported, readfail or readfail_normal")
    endif()
    # test builds only: the interactive rp2atu never falsifies the NOR result
    set(RP2ATU_NOR_PROBE_ID_rp2atu_test ${RP2ATU_NOR_PROBE_ID})
    set(RP2ATU_NOR_PROBE_ID_rp2atu 0)
    if(NOT RP2ATU_NOR_PROBE STREQUAL "off")
        message(WARNING "RP2ATU_NOR_PROBE=${RP2ATU_NOR_PROBE} applies to rp2atu_test only; rp2atu ignores it")
    endif()
    # U3 task 5 / U5 task 6: rp2atu_test attaches the hard disk C: (NOR store + PSRAM cache) and drive B: (program flash
    # region 13F000h-1FEFFFh, first start = erase-all + empty disk) like rp2atu. OFF (default): the test firmware never
    # opens either store, never writes the NOR or the B: flash area (box "Hard Disk C: Off", "Floppy B: None").
    option(RP2ATU_TEST_HDD "rp2atu_test: attach C: and B: - may write the NOR and the B: flash area" OFF)
    if(RP2ATU_TEST_HDD)
        set(RP2ATU_TEST_HDD_ID 1)
    else()
        set(RP2ATU_TEST_HDD_ID 0)
    endif()
    # U6a: rp2atu_test writes the DS3231 like rp2atu (a set by DOS - FreeDOS sets the clock at every boot - goes
    # to the chip). OFF (default): the test firmware only reads it (start, every POST); snapshots are dropped and counted
    # as "suppressed" in the "RP2ATU: rtc ..." line.
    option(RP2ATU_TEST_RTC_WRITE "rp2atu_test: write the DS3231 (DOS DATE/TIME, FreeDOS boot) like rp2atu" OFF)
    if(RP2ATU_TEST_RTC_WRITE)
        set(RP2ATU_TEST_RTC_WRITE_ID 1)
    else()
        set(RP2ATU_TEST_RTC_WRITE_ID 0)
    endif()
    # rp2atu_test only: core-0 PC sampling profiler (include/rp2atu/port/pcprof.h; "PROF" lines before the statistics line, mapped
    # to functions by tools/pcprof_map.py)
    option(RP2ATU_PCPROF "rp2atu_test: core-0 PC sampling profiler (SysTick, 5 kHz)" OFF)
    # Cache hit counting (cache_t.hits, ~3 instructions per hit): on for the U1
    # bring-up statistics line, OFF for performance measurements.
    option(RP2ATU_CACHE_HIT_COUNT "rp2atu/rp2atu_test: count cache hits (statistics line)" ON)
    add_library(rp2atu_core_board STATIC src/core_unity/cpu_unity.c ${CORE_NONCPU_SOURCES} ${BIOS_ROM_C})
    target_include_directories(rp2atu_core_board PUBLIC include ${RP2ATU_GENERATED_DIR})
    # -O3: +3.9 % CPUBENCH / +4.7 % whole-run cycles on the M0+ against -O2, RAM code +7.5 KB
    target_compile_options(rp2atu_core_board PRIVATE -Wall -Wextra -Werror -O3)
    target_compile_definitions(rp2atu_core_board PRIVATE RP2AT_CPU_HOT_RAM RP2AT_DEV_HOT_RAM
        RP2ATU_TERM_HOT_RAM)   # core 1: snapshot + vt_out diff in RAM (TERM_HOT, hot.h)
    if(NOT RP2ATU_CACHE_HIT_COUNT)
        # PUBLIC: cache.c and the core's fast path (cpu.c, cache.h inline) must agree
        target_compile_definitions(rp2atu_core_board PUBLIC RP2AT_CACHE_NO_HIT_COUNT)
    endif()
    set_target_properties(rp2atu_core_board PROPERTIES C_EXTENSIONS OFF)

    # Build ID (build date YYMMDD), regenerated at every build: the firmware's banner.
    add_custom_target(rp2atu_build_id
        COMMAND ${CMAKE_COMMAND} -DOUT=${RP2ATU_GENERATED_DIR}/build_id.h -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_id.cmake
        BYPRODUCTS ${RP2ATU_GENERATED_DIR}/build_id.h)

    # The floppy A: embedded in flash (src/hw/floppy_image.S, read through XIP, write-protected), one per firmware (U2b):
    # rp2atu gets the boot floppy - RP2ATU_FLOPPY, empty by default = bootdisk.img built in this build dir by
    # cmake/bootdisk.cmake from FreeDOS 1.4 + GW-BASIC in third_party/ (needs Python only, no host compiler) -,
    # rp2atu_test the test floppy (RP2ATU_TEST_FLOPPY, default the host build's testdisk.img: FreeDOS 1.4 + CPUBENCH +
    # PCTEST, which need the host binutils - a developer target). Both are GPL/MIT build products, never committed, see
    # THIRD_PARTY_NOTICES.md. A missing floppy turns the firmware's target into an error target that says what to do.
    set(RP2ATU_FLOPPY "" CACHE FILEPATH
        "rp2atu: floppy image embedded as A: (720 KB only - a larger image does not fit below drive B:; empty = the boot floppy built from third_party/)")
    set(RP2ATU_TEST_FLOPPY "${CMAKE_SOURCE_DIR}/build-host/testdisk.img" CACHE FILEPATH
        "rp2atu_test: the test floppy embedded in flash (CPUBENCH + PCTEST, ends with [exit N])")
    set(RP2ATU_FLOPPY_GENERATED_rp2atu FALSE)
    set(RP2ATU_FLOPPY_GENERATED_rp2atu_test FALSE)
    if(RP2ATU_FLOPPY)
        set(RP2ATU_FLOPPY_rp2atu "${RP2ATU_FLOPPY}")
        set(RP2ATU_FLOPPY_HINT_rp2atu "${RP2ATU_FLOPPY} (cache RP2ATU_FLOPPY) not found - fix the path, then re-run cmake")
    elseif(BOOTDISK_SOURCES_OK)
        set(RP2ATU_FLOPPY_rp2atu "${CMAKE_CURRENT_BINARY_DIR}/bootdisk.img")
        rp2atu_add_bootdisk(${RP2ATU_FLOPPY_rp2atu})
        set(RP2ATU_FLOPPY_GENERATED_rp2atu TRUE)
    else()
        set(RP2ATU_FLOPPY_rp2atu "")
        string(CONCAT RP2ATU_FLOPPY_HINT_rp2atu "the boot floppy needs FreeDOS 1.4 and GW-BASIC in "
               "${RP2ATU_THIRD_PARTY_DIR} - run ${RP2ATU_FETCH_HINT} in the source directory, then re-run cmake")
    endif()
    set(RP2ATU_FLOPPY_rp2atu_test "${RP2ATU_TEST_FLOPPY}")
    string(CONCAT RP2ATU_FLOPPY_HINT_rp2atu_test "${RP2ATU_TEST_FLOPPY} not found - configure and build the host "
           "preset first (cmake --preset host, cmake --build build-host), then re-run cmake")
    set(RP2ATU_FW_SOURCES src/hw/main_rp2atu.c src/hw/term_core1.c src/hw/uart_term.c src/hw/psram_backend.c
        src/hw/floppy_image.S src/hw/ws2812.c src/hw/settings_flash.c
        src/hw/board_clock.c src/hw/psram_spi.c src/hw/psram_qpi.c src/hw/qspi_bus.c src/hw/nor_spi.c
        src/hw/usb_desc.c src/hw/usb_msc_glue.c src/hw/bflash.c src/hw/board_wdog.c src/hw/rtc_i2c.c)
    # U5 task 6: watchdog test keys in the interactive firmware (Ctrl+] w = core 1 stalls,
    # Ctrl+] W = core 0 stalls, Ctrl+] p = panic, Ctrl+] h = HardFault, Ctrl+] d = USB disconnect without the interrupt
    # mask) - board tests of the watchdog and the crash records only, never default
    option(RP2ATU_WD_TEST "rp2atu: watchdog test keys Ctrl+] w / W / p / h / d (debug only)" OFF)
    if(RP2ATU_WD_TEST)
        set(RP2ATU_WD_TEST_ID 1)
        message(WARNING "RP2ATU_WD_TEST=ON: rp2atu has the watchdog test keys Ctrl+] w / W / d")
    else()
        set(RP2ATU_WD_TEST_ID 0)
    endif()
    # U5 task 1's probe build options (RP2ATU_MSC_PROBE, _RAM, _GESN) were removed in U5 task 6: the LUN is now driven by
    # usb_msc/usb_export (setup "USB: B: to PC" / "USB: C: to PC"); stale cache entries are dropped
    unset(RP2ATU_MSC_PROBE CACHE)
    unset(RP2ATU_MSC_PROBE_RAM CACHE)
    unset(RP2ATU_MSC_PROBE_GESN CACHE)
    set(RP2ATU_FLOPPY_DEPENDS)
    foreach(fw rp2atu rp2atu_test)
        if(RP2ATU_FLOPPY_GENERATED_${fw} OR (RP2ATU_FLOPPY_${fw} AND EXISTS "${RP2ATU_FLOPPY_${fw}}"))
            set(RP2ATU_FLOPPY_OK_${fw} TRUE)
            list(APPEND RP2ATU_FLOPPY_DEPENDS "${RP2ATU_FLOPPY_${fw}}")
        else()
            set(RP2ATU_FLOPPY_OK_${fw} FALSE)
        endif()
    endforeach()
    set_source_files_properties(src/hw/floppy_image.S PROPERTIES OBJECT_DEPENDS "${RP2ATU_FLOPPY_DEPENDS}")
    foreach(fw rp2atu rp2atu_test)
        if(NOT RP2ATU_FLOPPY_OK_${fw})
            # rp2atu is what a builder wants: a warning, and its error target is part of the default build (no silent
            # build without it); rp2atu_test is a developer target: a status line, not in the default build
            if(fw STREQUAL "rp2atu")
                message(WARNING "${fw}: ${RP2ATU_FLOPPY_HINT_${fw}}")
                set(rp2atu_all ALL)
            else()
                message(STATUS "${fw}: ${RP2ATU_FLOPPY_HINT_${fw}}")
                set(rp2atu_all)
            endif()
            add_custom_target(${fw} ${rp2atu_all} COMMAND ${CMAKE_COMMAND} -E echo "${fw}: ${RP2ATU_FLOPPY_HINT_${fw}}"
                COMMAND ${CMAKE_COMMAND} -E false VERBATIM)
            add_custom_target(flash_usb_${fw} COMMAND ${CMAKE_COMMAND} -E echo "${fw}: ${RP2ATU_FLOPPY_HINT_${fw}}"
                COMMAND ${CMAKE_COMMAND} -E false VERBATIM)
            continue()
        endif()
        add_executable(${fw} ${RP2ATU_FW_SOURCES})
        if(RP2ATU_FLOPPY_GENERATED_${fw})
            add_dependencies(${fw} bootdisk)
        endif()
        if(fw STREQUAL "rp2atu_test")
            target_compile_definitions(${fw} PRIVATE RP2ATU_TEST_MODE=1 RP2ATU_TEST_HDD=${RP2ATU_TEST_HDD_ID}
                                       RP2ATU_TEST_RTC_WRITE=${RP2ATU_TEST_RTC_WRITE_ID})
            if(RP2ATU_PCPROF)
                target_sources(${fw} PRIVATE src/hw/pcprof.c)
                target_compile_definitions(${fw} PRIVATE RP2ATU_PCPROF=1)
            endif()
        else()
            target_compile_definitions(${fw} PRIVATE RP2ATU_TEST_MODE=0)
        endif()
        add_dependencies(${fw} rp2atu_build_id)
        target_include_directories(${fw} PRIVATE src/hw ${RP2ATU_GENERATED_DIR})
        target_compile_definitions(${fw} PRIVATE "RP2ATU_FLOPPY=\"${RP2ATU_FLOPPY_${fw}}\"" RP2ATU_SYS_KHZ=${RP2ATU_EMU_SYS_KHZ}
            PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0 RP2ATU_QSPI_SPEED_ID=${RP2ATU_QSPI_SPEED_ID}
            RP2ATU_QSPI_FAIL_NORMAL=${RP2ATU_QSPI_FAIL_NORMAL_ID} RP2ATU_NOR_PROBE_ID=${RP2ATU_NOR_PROBE_ID_${fw}})
        # The M0+ has no divide instruction: the core's RAM code (REP batches, shifts, PIT/CMOS/rt clocks) calls the
        # SDK's divider and 64-bit multiply wrappers - in RAM as well, not through XIP.
        target_compile_definitions(${fw} PRIVATE PICO_DIVIDER_IN_RAM=1 PICO_INT64_OPS_IN_RAM=1)
        # The core-0 stack fills all of SCRATCH_Y (4 KB, default 2 KB): the INT 13h and port E9h
        # paths (CPU -> BIOS hook -> block device / console) are deep.
        # Core 1 (term_core1.c: terminal + USB CDC) gets SCRATCH_X (4 KB), stated explicitly.
        target_compile_definitions(${fw} PRIVATE PICO_STACK_SIZE=0x1000 PICO_CORE1_STACK_SIZE=0x1000)
        # stdio_usb must run on the default alarm pool's core: core 1 creates the pool itself (term_core1.c), the
        # runtime does not (core 0 then never uses sleep_ms / alarms).
        target_compile_definitions(${fw} PRIVATE PICO_RUNTIME_SKIP_INIT_DEFAULT_ALARM_POOL=1)
        target_link_libraries(${fw} rp2atu_core_board pico_stdlib pico_multicore hardware_pio hardware_clocks
            hardware_spi hardware_dma hardware_uart hardware_irq hardware_gpio hardware_vreg hardware_adc hardware_pll
            hardware_watchdog hardware_flash pico_flash hardware_i2c)
        target_compile_options(${fw} PRIVATE -Wall -Wextra -Werror)
        # U5: the application owns TinyUSB - composite device CDC (0/1) + reset (2) + MSC (3), descriptors
        # src/hw/usb_desc.c, configuration include/rp2atu/port/tusb_config.h, tud_task() in core 1's loop (thread mode).
        # pico_stdio_usb stays the console (application mode: no SDK descriptors / tusb_init / IRQ task); picotool -f
        # (reset interface + MS OS 2.0 descriptor) and the 1200 baud reset come from pico_usb_reset as before.
        target_link_libraries(${fw} tinyusb_device)
        target_compile_definitions(${fw} PRIVATE CFG_TUSB_CONFIG_FILE="rp2atu/port/tusb_config.h"
            PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1 PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1
            PICO_USB_RESET_SUPPORT_MS_OS_20_DESCRIPTOR=1 PICO_USB_RESET_MS_OS_20_DESCRIPTOR_ITF=2
            RP2ATU_WD_TEST=${RP2ATU_WD_TEST_ID})
        # board_wdog.c: the BOOTSEL entry turns the watchdog off first
        target_link_options(${fw} PRIVATE "LINKER:--wrap=rom_reset_usb_boot_extra")
        # every panic / hard_assert into the breadcrumbs, then a watchdog reset
        target_link_options(${fw} PRIVATE "LINKER:--wrap=panic")
        rp2atu_set_program_info(${fw})   # picotool info: version, project URL
        pico_enable_stdio_usb(${fw} 1)
        pico_enable_stdio_uart(${fw} 0)
        # U5 task 3 (U2: the settings sector): the image (incl. the embedded floppy) must end at or below the B: region;
        # before the extra outputs (see bench)
        rp2atu_flash_guard(${fw})
        pico_add_extra_outputs(${fw})
        rp2atu_flash_targets(${fw})   # flash_usb_rp2atu, flash_usb_rp2atu_test
        add_custom_command(TARGET ${fw} POST_BUILD
                           COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} -DELF=$<TARGET_FILE:${fw}>
                                   -DFUNCS=ru_pp_qpi_read,ru_pp_qpi_write
                                   -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/qpi_guard.cmake
                           VERBATIM)
    endforeach()

    # Release files in <build dir>/dist/ (docs/development.md, "Making a release"; cmake/release.cmake,
    # tools/mkrelease.py): rp2at-uart-<version>.uf2 (rp2atu), rp2at-uart-<version>-hwcheck.uf2 (bench), the archive
    # with the FreeDOS sources and the licence texts, SHA256SUMS.txt. "release" needs a clean git tree at the tag
    # v<version>, "dist" makes the same files without that check (to try it). Both need the boot floppy built here
    # (RP2ATU_FLOPPY empty) and the FreeDOS package archives (fetch_third_party.py --sources).
    set(RP2ATU_FREEDOS_SOURCES "${RP2ATU_THIRD_PARTY_DIR}/freedos-sources")
    foreach(kind release dist)
        if(kind STREQUAL "release")
            set(check ON)
        else()
            set(check OFF)
        endif()
        if(RP2ATU_FLOPPY_GENERATED_rp2atu)
            add_custom_target(${kind}
                COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DBIN=${CMAKE_CURRENT_BINARY_DIR}
                        -DVERSION=${RP2ATU_VERSION} "-DPYTHON=${RP2ATU_PYTHON}" -DSDK=${PICO_SDK_PATH}
                        -DSOURCES=${RP2ATU_FREEDOS_SOURCES} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/dist -DCHECK_GIT=${check}
                        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/release.cmake
                USES_TERMINAL VERBATIM)
            add_dependencies(${kind} rp2atu bench)
        else()
            add_custom_target(${kind}
                COMMAND ${CMAKE_COMMAND} -E echo "${kind}: needs the boot floppy built in this build directory - "
                        "RP2ATU_FLOPPY must be empty and third_party/ filled (${RP2ATU_FETCH_HINT} --sources)"
                COMMAND ${CMAKE_COMMAND} -E false VERBATIM)
        endif()
    endforeach()
endif()
