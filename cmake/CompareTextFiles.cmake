# cmake -DACTUAL=<file> -DEXPECTED=<file> -P CompareTextFiles.cmake
# Fails when the two text files differ, ignoring line endings.
foreach(_which ACTUAL EXPECTED)
    if(NOT EXISTS "${${_which}}")
        message(FATAL_ERROR "${_which} file '${${_which}}' does not exist")
    endif()
    file(READ "${${_which}}" _${_which})
    string(REPLACE "\r\n" "\n" _${_which} "${_${_which}}")
endforeach()
if(NOT _ACTUAL STREQUAL _EXPECTED)
    message(FATAL_ERROR "'${ACTUAL}' differs from '${EXPECTED}'")
endif()
