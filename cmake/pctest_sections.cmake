# pctest_sections.cmake - build check for PCTEST.COM (test/dos/pctest.S): the .COM file is the .text section
# only (objcopy -j .text), so every other section of the object must be empty - data put into .data, .bss or
# .rdata by mistake would otherwise be dropped silently.
# Run with cmake -P: -DOBJDUMP=<objdump> -DOBJ=<pctest.o>
cmake_minimum_required(VERSION 3.20)

execute_process(COMMAND "${OBJDUMP}" -h "${OBJ}" OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "pctest_sections: ${OBJDUMP} -h ${OBJ} failed (${rc})")
endif()
string(REPLACE "\n" ";" lines "${out}")
set(text_seen OFF)
foreach(line IN LISTS lines)
    # "  0 .text         00000e9c  00000000 ..." (index, name, size)
    if(line MATCHES "^ *[0-9]+ +([^ ]+) +([0-9a-fA-F]+) ")
        set(name ${CMAKE_MATCH_1})
        set(size ${CMAKE_MATCH_2})
        if(name STREQUAL ".text")
            set(text_seen ON)
        elseif(NOT size MATCHES "^0+$")
            message(FATAL_ERROR "pctest_sections: section ${name} of ${OBJ} is not empty (0x${size} bytes) - "
                                "PCTEST.COM is .text only, put everything into .text")
        endif()
    endif()
endforeach()
if(NOT text_seen)
    message(FATAL_ERROR "pctest_sections: no .text section in ${OBJ}")
endif()
