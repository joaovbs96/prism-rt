# The self-test's list has one line for each test: what the renderer prints meanwhile is in the
# report, not between the lines.
# -DPRISMRT=<exe> -DOUTPUT=<report>
execute_process(COMMAND "${PRISMRT}" --self-test "${OUTPUT}"
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0 OR NOT out MATCHES "Result: passed")
    message(FATAL_ERROR "exit ${result}:\n${out}\n${err}")
endif()
string(REGEX MATCH "\n  cpu start.*\n\nResult: " list "${out}")
string(REGEX REPLACE "\nResult: $" "" list "${list}")
string(REGEX REPLACE "\n  [a-z]+ [A-Za-z_ ]+ \\.\\.\\. [a-z ]+" "" rest "${list}")
string(STRIP "${rest}" rest)
if(list STREQUAL "" OR NOT rest STREQUAL "" OR NOT err STREQUAL "")
    message(FATAL_ERROR "messages in the list of tests: '${rest}'\n${out}\n${err}")
endif()
file(READ "${OUTPUT}" report)
if(NOT report MATCHES "log: PrismRT: motion blur")
    message(FATAL_ERROR "the report lacks the renderer's messages:\n${report}")
endif()
