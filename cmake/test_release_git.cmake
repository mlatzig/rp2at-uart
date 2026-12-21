# ctest release_git_check (script mode): the git check of cmake/release.cmake against a throw-away git repository in
# WORK (created fresh; never the project's repository). tools/mkrelease.py is replaced by a stub ("cmake -E true").
#   cmake -DGIT=<git> -DWORK=<dir> -DSCRIPT=<cmake/release.cmake> -P cmake/test_release_git.cmake
# Cases: untracked file -> refused ("has changes"), committed without tag -> refused ("has no tag"), tagged -> runs
# the stub, CHECK_GIT=OFF on a changed tree -> runs the stub.

cmake_policy(VERSION 3.25)   # script mode (-P) starts with old policies otherwise (CMake 3.x)

foreach(var GIT WORK SCRIPT)
    if(NOT ${var})
        message(FATAL_ERROR "test_release_git.cmake: -D${var}=... is missing")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(git)
    execute_process(COMMAND ${GIT} -C ${WORK} -c user.name=test -c user.email=test@example.invalid
                            -c commit.gpgsign=false -c tag.gpgsign=false ${ARGN}
                    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "git ${ARGN} failed: ${err}")
    endif()
endfunction()

# run release.cmake; expect = PASS or the text of the expected FATAL_ERROR
function(check name check_git expect)
    execute_process(COMMAND ${CMAKE_COMMAND} -DSRC=${WORK} -DBIN=${WORK} -DVERSION=9.9.9
                            "-DPYTHON=\"${CMAKE_COMMAND}\" -E true" -DSDK=${WORK} -DSOURCES=${WORK} -DOUT=${WORK}/dist
                            -DCHECK_GIT=${check_git} -P ${SCRIPT}
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " text "${out}${err}")
    if(expect STREQUAL "PASS")
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name}: expected success, got exit code ${rc}:\n${out}${err}")
        endif()
    elseif(rc EQUAL 0 OR NOT text MATCHES "${expect}")
        message(FATAL_ERROR "${name}: expected a failure with '${expect}', got exit code ${rc}:\n${out}${err}")
    endif()
    message(STATUS "${name}: ok")
endfunction()

git(init -q)
file(WRITE "${WORK}/a.txt" "a\n")
check(untracked ON "the working tree has changes")
check(unchecked_dirty OFF PASS)
git(add a.txt)
git(commit -q -m first)
check(untagged ON "HEAD has no tag v9.9.9")
git(tag -a v9.9.9 -m test)
check(tagged ON PASS)
file(WRITE "${WORK}/a.txt" "b\n")
check(modified_after_tag ON "the working tree has changes")
