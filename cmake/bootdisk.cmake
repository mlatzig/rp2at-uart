# The third-party inputs of the floppies (FreeDOS 1.4 floppy edition, TK Chia's GW-BASIC) and the boot floppy rule,
# shared by the host build (ctests) and the firmware build (rp2atu embeds the boot floppy as A:). The files are not in
# the repository: tools/fetch_third_party.py downloads them into third_party/ (git-ignored). Included after project().
#
# Cache variables:
#   RP2ATU_THIRD_PARTY_DIR  where fetch_third_party.py put the files (default third_party/ in the source tree)
#   RP2ATU_IMAGE_DIR        the FreeDOS 1.4 floppy edition with its subdirectory 144m/ (x86BOOT.img, x86DSK01-06.img);
#                           empty = <RP2ATU_THIRD_PARTY_DIR>/freedos
#   RP2ATU_GWBASIC_EXE      GW-BASIC, GWBASICA.EXE of TK Chia's release 20261005 (the variant with TIMER; stored on the
#                           floppy as BASIC\GWBASIC.EXE); empty = <RP2ATU_THIRD_PARTY_DIR>/gwbasic/GWBASICA.EXE
# Results: RP2ATU_FREEDOS_DIR, RP2ATU_FREEDOS_BOOT, RP2ATU_GWBASIC (the paths in use), BOOTDISK_SOURCES_OK,
# RP2ATU_FETCH_HINT (the command that fetches the files), function rp2atu_add_bootdisk(<img>).
# The check runs at configure time: after fetching, re-run cmake.

set(RP2ATU_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH
    "Third-party inputs of the floppies (filled by tools/fetch_third_party.py)")
set(RP2ATU_IMAGE_DIR "" CACHE PATH
    "FreeDOS 1.4 floppy edition, directory holding 144m/ (empty = RP2ATU_THIRD_PARTY_DIR/freedos)")
set(RP2ATU_GWBASIC_EXE "" CACHE FILEPATH
    "GW-BASIC GWBASICA.EXE of TK Chia's release 20261005 (empty = RP2ATU_THIRD_PARTY_DIR/gwbasic/GWBASICA.EXE)")

if(RP2ATU_IMAGE_DIR)
    set(RP2ATU_FREEDOS_DIR "${RP2ATU_IMAGE_DIR}/144m")
else()
    set(RP2ATU_FREEDOS_DIR "${RP2ATU_THIRD_PARTY_DIR}/freedos/144m")
endif()
if(RP2ATU_GWBASIC_EXE)
    set(RP2ATU_GWBASIC "${RP2ATU_GWBASIC_EXE}")
else()
    set(RP2ATU_GWBASIC "${RP2ATU_THIRD_PARTY_DIR}/gwbasic/GWBASICA.EXE")
endif()
set(RP2ATU_FREEDOS_BOOT "${RP2ATU_FREEDOS_DIR}/x86BOOT.img")

if(CMAKE_HOST_WIN32)
    set(RP2ATU_FETCH_HINT "py tools/fetch_third_party.py")
else()
    set(RP2ATU_FETCH_HINT "python3 tools/fetch_third_party.py")
endif()
# a non-default third-party directory: the script must write there
cmake_path(COMPARE "${RP2ATU_THIRD_PARTY_DIR}" EQUAL "${CMAKE_CURRENT_SOURCE_DIR}/third_party" rp2atu_tp_default)
if(NOT rp2atu_tp_default)
    string(APPEND RP2ATU_FETCH_HINT " --dest \"${RP2ATU_THIRD_PARTY_DIR}\"")
endif()

set(BOOTDISK_DISKS "${RP2ATU_FREEDOS_BOOT}")
foreach(n RANGE 1 6)
    list(APPEND BOOTDISK_DISKS "${RP2ATU_FREEDOS_DIR}/x86DSK0${n}.img")
endforeach()
set(BOOTDISK_SOURCES_OK TRUE)
set(rp2atu_missing)
foreach(src ${BOOTDISK_DISKS} "${RP2ATU_GWBASIC}")
    if(NOT EXISTS "${src}")
        set(BOOTDISK_SOURCES_OK FALSE)
        list(APPEND rp2atu_missing "${src}")
    endif()
endforeach()
if(NOT BOOTDISK_SOURCES_OK)
    list(JOIN rp2atu_missing "\n  " rp2atu_missing_text)
    message(WARNING "FreeDOS 1.4 / GW-BASIC files missing:\n  ${rp2atu_missing_text}\n"
                    "Fetch them with (in the source directory):\n  ${RP2ATU_FETCH_HINT}\n"
                    "then re-run cmake. Until then the boot floppy (firmware rp2atu) cannot be built and the host "
                    "ctests that boot FreeDOS are skipped.")
endif()

# The boot floppy (tools/mkbootdisk.py): FreeDOS 1.4 (boot disk + EDIT and CHKDSK from the install disks' package
# archive, tools/fdextract.py), GW-BASIC and the own files test/dos/bootdisk/ + test/dos/basic/*.BAS -> <img>, 720 KB
# (fixed since U5: 1.44 MB would not fit below the drive B: region of the program flash, cmake/flash_guard.cmake).
# The project's MIT text LICENSE goes to LICENSE\RP2ATU.TXT; README.TXT must name the project version (--version, set
# by cmake/version.cmake, included before this function is called).
# GPL/MIT build product, never committed. Adds the target bootdisk (ALL). Call only if BOOTDISK_SOURCES_OK.
function(rp2atu_add_bootdisk img)
    set(tools ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    file(GLOB bootdisk_text CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/bootdisk/*
         ${CMAKE_CURRENT_SOURCE_DIR}/test/dos/basic/*.BAS)
    add_custom_command(
        OUTPUT ${img}
        COMMAND ${RP2ATU_PYTHON} ${tools}/mkbootdisk.py ${RP2ATU_FREEDOS_DIR} ${RP2ATU_GWBASIC} ${img} --kb 720
                --license ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE --version ${RP2ATU_VERSION}
        DEPENDS ${tools}/mkbootdisk.py ${tools}/fdextract.py ${tools}/mktestdisk.py ${tools}/fat12.py
                ${tools}/mkfloppy.py ${bootdisk_text} ${BOOTDISK_DISKS} ${RP2ATU_GWBASIC}
                ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
        COMMENT "Writing the boot floppy bootdisk.img (tools/mkbootdisk.py)"
        VERBATIM)
    add_custom_target(bootdisk ALL DEPENDS ${img})
endfunction()
