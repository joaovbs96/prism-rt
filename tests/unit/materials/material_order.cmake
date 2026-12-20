# cmake -DTEST=<prism_material_order_test> -DOUT=<directory> -DSCENE=<scene>
#       -DBEFORE=<scene>[|<repairs>]^... -P material_order.cmake
# Renders SCENE alone in one process, and after each BEFORE scene in another,
# and fails unless every render after another scene is bitwise identical to
# the one alone.
string(REPLACE "^" ";" BEFORE "${BEFORE}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${TEST}" "${OUT}/alone.bin" "${SCENE}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
message("${out}${err}")
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "the render alone failed (exit ${result})")
endif()
set(index 0)
foreach(before IN LISTS BEFORE)
    math(EXPR index "${index} + 1")
    execute_process(COMMAND "${TEST}" "${OUT}/after_${index}.bin" "${before}" "${SCENE}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    message("${out}${err}")
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "the render after ${before} failed (exit ${result})")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}/alone.bin" "${OUT}/after_${index}.bin"
        RESULT_VARIABLE same)
    if(NOT same STREQUAL "0")
        list(APPEND differ "${before}")
    endif()
endforeach()
if(differ)
    message(FATAL_ERROR "the render differs from the one alone after: ${differ}")
endif()
