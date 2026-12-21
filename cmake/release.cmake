# The release files (script mode, run by the build targets "release" and "dist" of the firmware build; see
# docs/development.md, "Making a release"):
#   cmake -DSRC=<repository> -DBIN=<build dir> -DVERSION=<x.y.z> -DPYTHON=<python> -DSDK=<Pico SDK>
#         -DSOURCES=<FreeDOS package archives> -DOUT=<dist dir> -DCHECK_GIT=ON|OFF -P cmake/release.cmake
# CHECK_GIT=ON (target release): the working tree must be clean (no change, no untracked file that git would see) and
# HEAD must carry the tag v<version> - the release files are built from exactly the tagged sources.
# CHECK_GIT=OFF (target dist): the same files without the git check, to try the procedure; not for publishing.
# The files themselves come from tools/mkrelease.py (the firmware rp2atu.uf2 and bench.uf2 of BIN, the boot floppy
# BIN/bootdisk.img, the archive with the FreeDOS sources and the licence texts, SHA256SUMS.txt).

cmake_policy(VERSION 3.25)   # script mode (-P) starts with old policies otherwise (CMake 3.x)

foreach(var SRC BIN VERSION PYTHON SDK SOURCES OUT CHECK_GIT)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "release.cmake: -D${var}=... is missing")
    endif()
endforeach()

if(CHECK_GIT)
    find_program(RP2ATU_GIT git)
    if(NOT RP2ATU_GIT)
        message(FATAL_ERROR "release: git not found - a release is built from a tagged git working tree")
    endif()
    execute_process(COMMAND ${RP2ATU_GIT} -C ${SRC} status --porcelain
                    OUTPUT_VARIABLE git_status RESULT_VARIABLE git_rc OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT git_rc EQUAL 0)
        message(FATAL_ERROR "release: ${SRC} is not a git working tree")
    endif()
    if(NOT git_status STREQUAL "")
        message(FATAL_ERROR "release: the working tree has changes - commit them first (or build the target dist "
                            "to try the procedure):\n${git_status}")
    endif()
    execute_process(COMMAND ${RP2ATU_GIT} -C ${SRC} tag --points-at HEAD
                    OUTPUT_VARIABLE git_tags OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(REPLACE "\n" ";" git_tags "${git_tags}")
    if(NOT "v${VERSION}" IN_LIST git_tags)
        message(FATAL_ERROR "release: HEAD has no tag v${VERSION} (tags at HEAD: '${git_tags}') - tag the release "
                            "commit first: git tag -a v${VERSION} -m \"RP2AT-UART ${VERSION}\"")
    endif()
    message(STATUS "release: clean working tree, HEAD = v${VERSION}")
else()
    message(WARNING "dist: no git check - these files are for trying the procedure, not for publishing "
                    "(build the target release for that)")
endif()

# PYTHON is a launcher, perhaps with arguments ("py -3"), or the path of an interpreter, which may contain spaces
# ("C:/Program Files/Python312/python.exe"): an existing file is taken as one word, anything else split into words
if(EXISTS "${PYTHON}" AND NOT IS_DIRECTORY "${PYTHON}")
    set(python_cmd "${PYTHON}")
else()
    separate_arguments(python_cmd NATIVE_COMMAND "${PYTHON}")
endif()
execute_process(COMMAND ${python_cmd} ${SRC}/tools/mkrelease.py --version ${VERSION}
                        --uf2 ${BIN}/rp2atu.uf2 --hwcheck ${BIN}/bench.uf2 --bootdisk ${BIN}/bootdisk.img
                        --sources ${SOURCES} --sdk ${SDK} --out ${OUT} --repo ${SRC}
                RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "release: tools/mkrelease.py failed (exit code ${rc})")
endif()
