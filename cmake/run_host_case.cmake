# run_host_case.cmake - one rp2atu_host ctest (rp2at-uart H1 task 6): runs the runner with stdin from INPUT and checks the
# exit code and the output. Usage:
#   cmake -DEXE=<rp2atu_host> -DARGS=<a|b|...> -DEXPECT_EXIT=<n> [-DINPUT=<text>] [-DINPUT_DELAY=<s>]
#         [-DEXPECT=<s1|s2|...>] [-DREJECT=<s1|s2|...>] [-DSTART_LINE=<glob>] [-DPRE_COMMAND=<cmd|arg|...>]
#         [-DPRE_COMMAND2=<cmd|arg|...>]
#         [-DPOST_CHECK=<cmd|arg|...>] [-DPOST_CHECK2=<cmd|arg|...>] -P run_host_case.cmake
# START_LINE: the first output line must equal this text, where one "*" stands for any text (no placeholders here:
# "<CR>" in START_LINE is the four characters).
# INPUT_DELAY: the input goes through a pipe from a second cmake process (this script with DELAYED_CAT) that sleeps
# that many seconds before writing it - a real late stdin, as from "(sleep 1; printf ...) | rp2atu_host".
# "|" separates list items. In INPUT, EXPECT and REJECT the placeholders <CR>, <LF>, <GS> (1Dh, Ctrl+]) and <QT> (a
# double quote, for the channel's wait "<text>" <s>) stand for those bytes, <xHH> for the byte HH (hex, 01-FF - not
# <x00>: CMake strings hold no NUL; the runner's output is read as UTF-8, so e.g. <xE2><x95><x91> is the CP437 BAh
# frame character). EXPECT/REJECT items are plain substrings (no regex) that must / must not occur in stdout; CR LF
# counts as LF on both sides.
# PRE_COMMAND (U2): a command run before the runner (list items as in ARGS), e.g. removing or writing a --settings
# file; its exit code must be 0. PRE_COMMAND2 (U5 task 5): a second one, run after it.
# POST_CHECK: a command run after the runner (list items as in ARGS, same placeholders), e.g. a script that
# checks a file the runner wrote; its exit code must be 0. POST_CHECK2 (U5 task 5): a second one.
cmake_minimum_required(VERSION 3.18)

# Helper mode: sleep DELAY seconds, then copy the file DELAYED_CAT to stdout.
if(DEFINED DELAYED_CAT)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep "${DELAY}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${DELAYED_CAT}")
    return()
endif()

if(NOT DEFINED EXE OR NOT DEFINED EXPECT_EXIT)
    message(FATAL_ERROR "run_host_case.cmake: EXE and EXPECT_EXIT are required")
endif()

string(ASCII 13 cr)
string(ASCII 10 lf)
string(ASCII 29 gs)
string(ASCII 34 qt)
# CMake lists cannot hold "[" / "]" safely (bracket nesting stops the ";" split): they travel as <LB>/<RB>.
function(split out text)
    string(REPLACE "[" "<LB>" text "${text}")
    string(REPLACE "]" "<RB>" text "${text}")
    string(REPLACE "|" ";" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(unescape out text)
    string(REPLACE "<LB>" "[" text "${text}")
    string(REPLACE "<RB>" "]" text "${text}")
    string(REPLACE "<CR>" "${cr}" text "${text}")
    string(REPLACE "<LF>" "${lf}" text "${text}")
    string(REPLACE "<GS>" "${gs}" text "${text}")
    string(REPLACE "<QT>" "${qt}" text "${text}")
    # <xHH>: one byte (U2b), e.g. the UTF-8 bytes of a frame character - ctest passes the arguments in the ANSI
    # code page on Windows, so non-ASCII text cannot be written directly
    while(text MATCHES "<x([0-9A-Fa-f][0-9A-Fa-f])>")
        set(hex "${CMAKE_MATCH_1}")
        math(EXPR code "0x${hex}")
        string(ASCII ${code} byte)
        string(REPLACE "<x${hex}>" "${byte}" text "${text}")
    endwhile()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

foreach(pre_var PRE_COMMAND PRE_COMMAND2)
    if(DEFINED ${pre_var} AND NOT ${pre_var} STREQUAL "")
        split(pre_items "${${pre_var}}")
        set(pre_cmd)
        foreach(a IN LISTS pre_items)
            unescape(a "${a}")
            list(APPEND pre_cmd "${a}")
        endforeach()
        execute_process(COMMAND ${pre_cmd} RESULT_VARIABLE pre_rc)
        if(NOT pre_rc EQUAL 0)
            message(FATAL_ERROR "run_host_case.cmake: ${pre_var} failed (${pre_rc})")
        endif()
    endif()
endforeach()

split(args "${ARGS}")
set(arg_list)
foreach(a IN LISTS args)
    unescape(a "${a}")
    list(APPEND arg_list "${a}")
endforeach()
unescape(input "${INPUT}")
string(MD5 tag "${EXE}|${ARGS}|${INPUT}")
set(input_file "${CMAKE_CURRENT_BINARY_DIR}/host_case_${tag}.in")
file(WRITE "${input_file}" "${input}")

if(DEFINED INPUT_DELAY)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DDELAYED_CAT=${input_file}" "-DDELAY=${INPUT_DELAY}" -P "${CMAKE_CURRENT_LIST_FILE}"
        COMMAND "${EXE}" ${arg_list}
        OUTPUT_VARIABLE out
        ENCODING UTF8
        ERROR_VARIABLE err
        RESULT_VARIABLE rc)
else()
    execute_process(COMMAND "${EXE}" ${arg_list}
        INPUT_FILE "${input_file}"
        OUTPUT_VARIABLE out
        ENCODING UTF8
        ERROR_VARIABLE err
        RESULT_VARIABLE rc)
endif()
file(REMOVE "${input_file}")
# Line ends are compared as LF only (execute_process turns CR LF into LF on Windows).
string(REPLACE "${cr}${lf}" "${lf}" out "${out}")
message("--- stdout ---\n${out}\n--- stderr ---\n${err}\n--- exit ${rc} ---")

set(failed FALSE)
if(NOT rc STREQUAL "${EXPECT_EXIT}")
    message("FAIL: exit code ${rc}, expected ${EXPECT_EXIT}")
    set(failed TRUE)
endif()
if(DEFINED START_LINE)
    string(FIND "${out}" "${lf}" eol)
    string(SUBSTRING "${out}" 0 ${eol} first)
    string(FIND "${START_LINE}" "*" star)
    if(star EQUAL -1)
        set(ok_start FALSE)
        if(first STREQUAL START_LINE)
            set(ok_start TRUE)
        endif()
    else()
        string(SUBSTRING "${START_LINE}" 0 ${star} prefix)
        math(EXPR rest "${star} + 1")
        string(SUBSTRING "${START_LINE}" ${rest} -1 suffix)
        string(LENGTH "${first}" first_len)
        string(LENGTH "${prefix}" prefix_len)
        string(LENGTH "${suffix}" suffix_len)
        set(ok_start FALSE)
        math(EXPR min_len "${prefix_len} + ${suffix_len}")
        if(first_len GREATER_EQUAL min_len)
            string(SUBSTRING "${first}" 0 ${prefix_len} head)
            math(EXPR tail_at "${first_len} - ${suffix_len}")
            string(SUBSTRING "${first}" ${tail_at} -1 tail)
            if(head STREQUAL prefix AND tail STREQUAL suffix)
                set(ok_start TRUE)
            endif()
        endif()
    endif()
    if(NOT ok_start)
        message("FAIL: start line \"${first}\" does not match \"${START_LINE}\"")
        set(failed TRUE)
    endif()
endif()
if(DEFINED EXPECT AND NOT EXPECT STREQUAL "")
    split(items "${EXPECT}")
    foreach(item IN LISTS items)
        unescape(item "${item}")
        string(REPLACE "${cr}${lf}" "${lf}" item "${item}")
        string(FIND "${out}" "${item}" pos)
        if(pos EQUAL -1)
            message("FAIL: output lacks \"${item}\"")
            set(failed TRUE)
        endif()
    endforeach()
endif()
if(DEFINED REJECT AND NOT REJECT STREQUAL "")
    split(items "${REJECT}")
    foreach(item IN LISTS items)
        unescape(item "${item}")
        string(REPLACE "${cr}${lf}" "${lf}" item "${item}")
        string(FIND "${out}" "${item}" pos)
        if(NOT pos EQUAL -1)
            message("FAIL: output contains \"${item}\"")
            set(failed TRUE)
        endif()
    endforeach()
endif()
foreach(check_var POST_CHECK POST_CHECK2)
    if(DEFINED ${check_var} AND NOT ${check_var} STREQUAL "")
        split(check_items "${${check_var}}")
        set(check_cmd)
        foreach(a IN LISTS check_items)
            unescape(a "${a}")
            list(APPEND check_cmd "${a}")
        endforeach()
        execute_process(COMMAND ${check_cmd} OUTPUT_VARIABLE check_out ERROR_VARIABLE check_err RESULT_VARIABLE check_rc)
        message("--- ${check_var} ---
${check_out}${check_err}--- exit ${check_rc} ---")
        if(NOT check_rc EQUAL 0)
            message("FAIL: ${check_var} exit ${check_rc}")
            set(failed TRUE)
        endif()
    endif()
endforeach()
if(failed)
    message(FATAL_ERROR "host case failed")
endif()
